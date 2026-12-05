/**
 * @file camera_controller.h
 * @brief Mouse-orbit and fly camera control, driving the owning SceneObject's Transform.
 *
 * Orbit mode is a true spherical-coordinates rig: yaw/pitch/distance around a target point,
 * which may be a fixed world-space point or a named GameObject followed with exponential
 * smoothing (see `tracker`).
 *
 * Orbit input is the mouse (yaw/pitch) and the wheel (distance), plus -- where a scene opts in
 * with `key_orbit_speed_deg_per_sec` -- WASD and the arrow keys turning the same two angles.
 *
 * `movement_smoothing` (0..1) adds drag to the camera's own response to mouse and scroll
 * input, independent of `follow_smoothing` (which only smooths a moving *target*'s
 * position). Yaw/pitch/distance are accumulated instantly into raw targets every frame; what
 * movement_smoothing changes is how quickly the applied pose chases those targets -- 0
 * chases them in the same frame, 1 chases them over roughly a couple of seconds without ever
 * fully stopping.
 *
 * Per-frame input is pushed in by the caller (toy::core::Engine::tick()) BEFORE
 * SceneManager::update() runs, rather than read from an Input or Window here -- that keeps
 * the component testable without a live GLFW window, matching InputMap's own design.
 *
 * Fly mode moves along the CURRENT world matrix's own basis columns (convention-free), and
 * its look handling assumes local Z is forward (Blender's convention, matching every camera
 * authored elsewhere in this workspace). It turns with the MOUSE (`mouse_sensitivity`,
 * `invert_x`, `invert_y` -- the same three keys orbit uses) and with the arrow keys
 * (`look_speed_deg_per_sec`); the two add into the same angles. Its lift axis is world up, or
 * the local up where the scene has a gravity source, so the free camera of a round world rises
 * away from the surface rather than along +Z.
 *
 * A tracking Orbit camera COLLIDES (`collide`, on by default): each frame a sphere of
 * `collision_radius` is cast from the target toward the desired camera position through the
 * scene's physics world, ignoring the tracked object (and everything under it), and the camera
 * is pulled in to the first hit -- quickly (`collision_in_speed`), then eased back out
 * (`collision_out_speed`) once the view clears. Cameras with a static `target` don't collide.
 *
 * FirstPerson mode sits at the tracked object's origin plus `eye_height`, the mouse turning
 * yaw and pitch; the yaw also turns the tracked object (CharacterController::set_facing_yaw()
 * when it has one, else its Transform's Z rotation), the pitch stays on the camera.
 */

#ifndef TOYENGINE_SCENE_CAMERA_CONTROLLER_H
#define TOYENGINE_SCENE_CAMERA_CONTROLLER_H

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <iostream>
#include <string>

#include <coopa/scene/scene.h>



namespace toy {
namespace scene {

/**
 * @enum CameraControlMode
 * @brief Which control scheme CameraController applies each update().
 */
enum class CameraControlMode {
    Orbit,       /**< Spherical orbit around a fixed point or tracked GameObject. */
    Fly,         /**< Free WASD + look movement, no target. */
    FirstPerson  /**< At the tracked GameObject's eye height; mouse yaw turns the object too. */
};

/**
 * @class CameraController
 * @brief Drives the owning SceneObject's Transform in Orbit or Fly mode.
 *
 * Orbit mode always looks directly at its target (a `tracker` GameObject
 * followed with `follow_smoothing`, or else the static `target` point, both
 * offset by `target_offset`). The mouse drives yaw/pitch continuously (no
 * button gate -- see Engine's cursor-capture wiring), pitch is clamped to
 * `[min_pitch_deg, max_pitch_deg]`, and the scroll wheel zooms `distance`
 * along the camera-to-target axis between `min_distance` and `max_distance`.
 * `movement_smoothing` (0..1) then adds drag to how quickly the camera's
 * actual pose chases that input -- see the file doc above.
 *
 * Example YAML:
 * @code
 * - type: CameraController
 *   mode: orbit
 *   tracker: player
 *   target_offset: { x: 0.0, y: 0.0, z: 1.0 }
 *   follow_smoothing: 8.0
 *   movement_smoothing: 0.3
 *   mouse_sensitivity: 0.15
 *   look_button: right          # hold to turn; omit for a continuous turn
 *   key_pan_speed: 0.0          # arrow keys slide a static target; 0 leaves them alone
 *   zoom_speed: 1.0
 *   min_distance: 1.0
 *   max_distance: 20.0
 *   min_pitch_deg: 0.0
 *   max_pitch_deg: 85.0
 * @endcode
 */
class CameraController : public coopa::scene::Component {
public:
    std::string type_name() const override { return "CameraController"; }

    CameraControlMode mode = CameraControlMode::Orbit;

    // --- Orbit target ---
    std::string tracker        = "";              /**< Name of a GameObject to follow; empty uses `target`. */
    glm::vec3   target         = glm::vec3(0.0f); /**< Static target point, used when `tracker` is empty or unresolved. */
    glm::vec3   target_offset  = glm::vec3(0.0f); /**< World-space offset added to the resolved target point (in a gravity field: in the target's own frame, z along its up). */
    float       follow_smoothing = 10.0f;         /**< Exponential follow rate (1/sec); <= 0 snaps instantly. */

    // --- Orbit geometry ---
    // distance/yaw_deg/pitch_deg default to sentinels meaning "derive from the
    // seed Transform in start()" (see start()'s own doc below). Set any of
    // them explicitly in YAML to skip that derivation for just that value.
    float distance  = -1.0f;         /**< Orbit radius; < 0 derives from the seed transform. */
    float yaw_deg   = kUnset;        /**< Orbit azimuth in degrees; kUnset derives from the seed transform. */
    float pitch_deg = kUnset;        /**< Orbit elevation in degrees; kUnset derives from the seed transform. */

    float min_pitch_deg = 0.0f;   /**< Lower elevation clamp. */
    float max_pitch_deg = 85.0f;  /**< Upper elevation clamp (kept off vertical to avoid a gimbal flip). */
    float min_distance  = 0.5f;   /**< Lower zoom clamp. */
    float max_distance  = 100.0f; /**< Upper zoom clamp. */

    /**
     * @brief Zoom-coupled pitch: with either set, `pitch_deg` is driven entirely from `distance`
     *        (linearly between these two, at `min_distance`/`max_distance`) instead of the mouse
     *        or keys -- a whole world in frame at `max_distance` and a ground-level look
     *        at `min_distance` need different elevations, not a user's drag to find them. Only
     *        one needs setting; the other end holds whatever pitch_deg already is (the seed
     *        transform's, or the other field, if both are set). kUnset (the default) leaves
     *        pitch entirely to the mouse/keys.
     */
    float pitch_at_min_distance_deg = kUnset;
    /** @brief The other end of the zoom-coupled pitch range; see pitch_at_min_distance_deg. */
    float pitch_at_max_distance_deg = kUnset;

    /**
     * @brief Zoom-coupled LOOK direction: how far the view tilts off the target toward the
     *        local horizon, 0 = straight at the target, 1 = along the surface tangent.
     *
     * `pitch_at_*_distance_deg` moves the camera around the orbit sphere but the view still
     * points at the target, so close up the ground is always seen straight down. These two tilt
     * the view itself, interpolated by `distance` exactly as the pitch pair is: set
     * `tangent_at_min_distance: 1` with `tangent_at_max_distance: 0` and zooming in swings the
     * camera from holding a whole round world to looking out along its horizon, which is the
     * difference between a map and standing on a world.
     *
     * The tilt is a rotation of 90 degrees * this amount in the orbit's own meridian plane, so
     * it composes with a gravity field's frame the same way the rest of the orbit pose does.
     * kUnset (the default) on both leaves the view pointed at the target.
     */
    float tangent_at_min_distance = kUnset;
    /** @brief The other end of the zoom-coupled tangent range; see tangent_at_min_distance. */
    float tangent_at_max_distance = kUnset;

    /**
     * @brief The distance band both zoom-coupled curves above interpolate over, instead of the
     *        whole `min_distance`..`max_distance` zoom range.
     *
     * The curves are linear in DISTANCE, which only reads as "coupled to the zoom" while the
     * range is a few times its own near end. Over a range spanning orders of magnitude -- a rig
     * whose zoom reaches from just off a surface out to a whole star system -- the near end is
     * a fraction of a per cent of the far one, so every distance but the very furthest
     * normalises to ~0 and the `*_at_min_distance` end is effectively held throughout. This pair
     * is the band that matters: the curves reach their min end at `zoom_curve_near_distance`,
     * their max end at `zoom_curve_far_distance`, and hold the max end everywhere beyond it.
     *
     * kUnset (the default) on both normalises over `min_distance`..`max_distance`, which is
     * what a rig with a narrow range wants.
     *
     * A band authored COLLAPSED (`far <= near`) pins both curves to their max end. That is how a
     * system deriving the band per target turns the coupling off for a target that has no band
     * -- a camera in open space with nothing to tilt toward -- without overwriting the amounts
     * the scene authored.
     */
    float zoom_curve_near_distance = kUnset;
    /** @brief The far end of the zoom-coupled curves' band; see zoom_curve_near_distance. */
    float zoom_curve_far_distance = kUnset;

    // --- Orbit input tuning ---
    float mouse_sensitivity      = 0.15f; /**< Degrees of yaw/pitch per pixel of mouse motion. */
    bool  invert_x               = false; /**< Flips yaw direction. */
    bool  invert_y               = false; /**< Flips pitch direction. */
    float zoom_speed             = 1.0f;  /**< World units per unit of scroll input. */

    /**
     * @brief Fraction of the CURRENT distance one notch of scroll crosses; 0 uses `zoom_speed`.
     *
     * A fixed step cannot serve a zoom range that spans orders of magnitude. Sized for the near
     * end it takes hundreds of notches to reach the far one; sized for the far end the first
     * notch leaves the subject entirely. A fraction is the same gesture at both: 0.15 moves 15%
     * of the way in per notch whatever the distance, and crosses a range of ratio `r` in
     * `ln(r) / ln(1.15)` notches -- 42 of them over 5..1700, the same count `zoom_speed: 2`
     * gives over 5..90. `zoom_speed` is ignored while this is above 0.
     */
    float zoom_proportional      = 0.0f;
    float auto_rotate_deg_per_sec = 0.0f; /**< Extra constant yaw added every frame; 0 disables it. */

    /**
     * @brief Orbit speed from the KEYS, degrees per second; 0 (the default) leaves them alone.
     *
     * WASD (and the arrow keys) turn the orbit the way the mouse does: A/D yaw, W/S pitch, into
     * the same clamps. Off by default, and deliberately: the engine pushes those axes into every
     * CameraController whatever its mode, so a scene whose WASD walks a character would otherwise
     * swing the camera with every step. Scenes where nothing else wants the keys -- a model
     * viewer, a map screen -- set a speed and get a keyboard orbit for free.
     */
    float key_orbit_speed_deg_per_sec = 0.0f;

    /**
     * @brief Pan speed from the KEYS, world units per second; 0 (the default) leaves them alone.
     *
     * The arrow keys (`look_input`) slide the static `target` in the camera's own horizontal
     * plane -- right/left along the current yaw, up/down along world Z -- instead of turning the
     * orbit, so a scene can offer "right-mouse to look, arrows to move" without the two fighting
     * over the same keys (`key_orbit_speed_deg_per_sec`, which also reads the arrows, stays 0 in
     * that case). No effect with a `tracker` set: a tracked camera panning off its own subject
     * would just fight the follow every frame.
     */
    float key_pan_speed = 0.0f;
    bool  capture_cursor         = true;  /**< Whether Engine should hide/unbound the cursor for this controller. */
    /**
     * @brief Mouse button that must be held for the mouse to turn the camera: "" (the default)
     *        turns continuously, or "left" / "right" / "middle".
     *
     * The pair to `capture_cursor`. A game that hides the pointer wants the continuous turn --
     * there is no cursor to lose. A game that KEEPS its pointer (to click a target, to drag an
     * inventory) cannot: every mouse move would spin the world. Holding a button is how every
     * such game resolves it, so this is where the choice lives rather than in each game's own
     * component.
     */
    std::string look_button;

    /**
     * Drag on the camera's own response to mouse/scroll input, clamped to
     * [0, 1]. 0 applies input the same frame it arrives (this component's
     * original, undamped behavior); 1 applies it with heavy lag -- roughly a
     * couple of seconds to catch up -- without ever fully freezing. Distinct
     * from follow_smoothing, which only smooths a moving tracker's position,
     * not the camera's own reaction to yaw/pitch/zoom input.
     */
    float movement_smoothing = 0.0f;

    // --- Orbit collision (tracking cameras only) ---
    bool  collide             = true;  /**< Pull in when geometry blocks the view of the tracked object. */
    float collision_radius    = 0.2f;  /**< Radius of the sphere cast from the target toward the camera. */
    float collision_in_speed  = 25.0f; /**< Pull-in rate (1/s, exponential); <= 0 snaps. */
    float collision_out_speed = 4.0f;  /**< Recovery rate (1/s, exponential); <= 0 snaps. */

    // --- FirstPerson ---
    float eye_height               = 1.6f;  /**< Camera height above the tracked object's origin. */
    float first_person_pitch_limit = 85.0f; /**< Look up/down clamp, degrees either side of level. */

    // --- Fly parameters ---
    /** @brief Travel speed in world units per second at full stick, along the camera's own basis. */
    float move_speed             = 5.0f;
    /** @brief Arrow-key turn rate. The mouse turns the same angles through `mouse_sensitivity`. */
    float look_speed_deg_per_sec = 90.0f;

    // --- Per-frame input, set by the caller before Scene::update() ---
    glm::vec2 mouse_delta = glm::vec2(0.0f); /**< Orbit: raw mouse motion in pixels this frame. */
    float     scroll_input = 0.0f;           /**< Orbit: scroll wheel notches this frame (+ = zoom in). */
    glm::vec3 move_input = glm::vec3(0.0f);  /**< Fly: x=strafe, y=forward, z=world-up. Orbit: x/y turn it, with `key_orbit_speed_deg_per_sec`. */
    glm::vec2 look_input = glm::vec2(0.0f);  /**< Fly: x=yaw delta, y=pitch delta. Orbit: the arrow keys' half of the turn above. */

    /**
     * @brief Seeds orbit geometry from the owner's initial Transform.
     *
     * Runs once when the scene finishes loading (see coopa::scene::Component::start()'s
     * own doc). Any of distance/yaw_deg/pitch_deg left at their sentinel default
     * is derived from the current position relative to the (possibly tracked)
     * target, so a scene authored by placing the camera by hand doesn't jump
     * on frame one.
     */
    void start() override;

    void update(float dt) override;

    /** @brief The orbit radius actually applied after collision (== orbit_distance() when clear). */
    float collided_distance() const { return collision_distance_ < 0.0f ? smoothed_distance_ : collision_distance_; }

    /**
     * @brief Current smoothed camera-to-target orbit radius, in world units.
     *
     * Meaningful only in Orbit mode (0 in Fly mode, which has no target). Exposed
     * for DofPass's `dof_focus_mode: orbit_target` autofocus (see
     * ToyRenderPipeline::render()): the orbit rig already IS a camera-to-subject
     * distance, so autofocus reads this directly rather than re-deriving it.
     */
    float orbit_distance() const { return mode == CameraControlMode::Orbit ? collided_distance() : 0.0f; }

    /**
     * @brief The point the orbit is measured around: the tracked object's world position, else
     *        the static `target`, either way plus `target_offset`. Meaningless in Fly mode.
     *
     * The companion to orbit_distance(), exposed for the same reason: a system that needs the
     * camera's SUBJECT rather than its eye -- what to keep colliders under, what to frame a
     * zoom range around -- would otherwise re-resolve `tracker` by name and re-apply the offset
     * itself, which is this rig's business and not its caller's. Unsmoothed: this is where the
     * orbit is heading, not where the eased pose has reached.
     */
    glm::vec3 orbit_target() const { return resolve_target_(); }

    /**
     * @brief Applies the current `target`, `yaw_deg`, `pitch_deg` and `distance` at once, with
     *        no drag.
     *
     * Both halves: the pose the camera holds AND the point it orbits. A caller that has just
     * written `target` and `distance` wants the camera there this frame, not easing in from the
     * pose and pivot it currently holds over the next second.
     *
     * start() ends by doing exactly this, so that frame one draws at the authored pose with no
     * drag lag. Anything that writes those fields AFTER start() -- a sizer deriving them from
     * the world, a Mount handing the camera over -- otherwise leaves the smoothed pose chasing
     * from the authored value to the new one, visibly, at whatever rate `movement_smoothing`
     * sets. Call this when the new pose should be where the camera already is, and do NOT call
     * it when the chase is the point (a correction mid-play reads better easing in).
     */
    void snap_to_targets();

    /**
     * @brief The basis `target_offset` is read in as of this frame's own update() -- see that
     *        field's doc. A read of state already computed this frame, not a recomputation: the
     *        basis is parallel-transported incrementally (`field_y_` carries a reference forward
     *        from call to call), so a second call with its own target would integrate the
     *        transport twice and drift it. A caller that writes `target_offset` from outside
     *        (earlier in the same frame, or the previous one) wants this rather than reaching
     *        into the private fields `update_orbit_()` itself maintains.
     *
     * @param out Receives the basis (x, y, z columns): `cross(field_y_, field_up_)`, `field_y_`,
     *        `field_up_`. Untouched when this returns false.
     * @return Whether a gravity field is active; false (identity, left in `out`) is the flat
     *        world, where `target_offset` is already plain world space.
     */
    bool field_basis(glm::mat3& out) const {
        if (!field_) return false;
        out = glm::mat3(glm::cross(field_y_, field_up_), field_y_, field_up_);
        return true;
    }

private:
    /** @brief Sentinel meaning "not set in YAML, derive from the seed transform in start()". */
    static constexpr float kUnset = -10000.0f;

    // movement_smoothing==1 maps to this retention rather than to 1.0 exactly, so
    // "quite slow" never becomes "frozen forever" -- see update_orbit_()'s doc comment.
    static constexpr float kMaxMovementRetention  = 0.995f;
    // Reference frame rate the kMaxMovementRetention figure above was tuned against;
    // retention is raised to (dt * this) so the drag feels the same at any tick rate.
    static constexpr float kSmoothingReferenceFps = 60.0f;
    // Ceiling on the notches one frame of scroll may feed `zoom_proportional`'s exponent. Far
    // more than any range needs (0.15 crosses 7700:1 in 64), and enough to keep a saturating
    // input -- a trackpad fling, a test's 1000 -- from overflowing the power to infinity.
    static constexpr float kMaxZoomNotchesPerFrame = 64.0f;

    /**
     * @brief Resolves the current target point: the named `tracker` object's
     * world position if set and found, else the static `target` -- either
     * way plus `target_offset`.
     *
     * Resolved by name every call rather than caching a SceneObject*: this is
     * a linear DFS over a handful of objects (Scene::find_object()), which is
     * negligible next to the several full-scene traversals the render
     * pipeline already performs every frame, and it sidesteps a dangling
     * pointer if the tracked object is ever destroyed or the scene reloaded.
     */
    /** @brief The `tracker` object, or nullptr (no tracker, or not found). */
    coopa::scene::SceneObject* tracked_object_() const {
        return (!tracker.empty() && scene) ? scene->find_object(tracker) : nullptr;
    }

    glm::vec3 resolve_target_() const;

    void update_orbit_(coopa::util::Transform& t, float dt);

    /**
     * @brief How far from `target` along `dir` the camera can sit: the distance a
     *        `collision_radius` sphere travels before touching anything that isn't the tracked
     *        object (or under it), or `distance` when nothing is in the way. No physics system:
     *        `distance`.
     */
    float collision_limit_(const glm::vec3& target, const glm::vec3& dir, float distance) const;

    void update_first_person_(coopa::util::Transform& t, float dt);

    void update_fly_(coopa::util::Transform& t, float dt);

    glm::vec3 smoothed_target_ = glm::vec3(0.0f);
    float smoothed_yaw_deg_    = 0.0f; /**< Applied yaw; chases yaw_deg at a rate set by movement_smoothing. */
    float smoothed_pitch_deg_  = 0.0f; /**< Applied pitch; chases pitch_deg at a rate set by movement_smoothing. */
    float smoothed_distance_   = 0.0f; /**< Applied distance; chases distance at a rate set by movement_smoothing. */
    float collision_distance_  = -1.0f; /**< Orbit radius after collision; < 0 until the first collided frame. */
    mutable bool warned_missing_tracker_ = false;

    /**
     * @brief Orbit where gravity is a field (the physics world has gravity sources):
     *        the frame the orbit's yaw and pitch are measured in, up away from the pull at the
     *        target and its yaw-0 forward carried along as the target moves (parallel transport,
     *        as CharacterController does). Returns false (and the orbit stays in the world frame,
     *        exactly as without a field) when there is no field.
     */
    /** @brief The 0..1 look tilt for the current smoothed distance; see tangent_at_min_distance. */
    float tangent_amount_() const;
    float zoom_curve_t_(float at_distance) const;

    bool field_frame_(const glm::vec3& target, glm::mat3& out);

    bool      field_ = false;
    glm::vec3 field_up_{0.0f, 0.0f, 1.0f};
    glm::vec3 field_y_{0.0f, 1.0f, 0.0f};
};

} // namespace scene
} // namespace toy

#endif // TOYENGINE_SCENE_CAMERA_CONTROLLER_H
