#include <toyengine/scene/camera_controller.h>

#include <coopa/scene/component.h>
#include <coopa/scene/components/transform_component.h>
#include <coopa/scene/scene_object.h>
#include <coopa/util/transform.h>
#include <physxcoopa/components/rigidbody.h>
#include <physxcoopa/system/physics_system.h>
#include <toyengine/scene/character_controller.h>

#include <glm/gtx/quaternion.hpp>

namespace toy {
namespace scene {

void CameraController::start() {
    if (!owner) return;
    auto* tc = owner->get_transform();
    if (!tc) return;

    if (mode == CameraControlMode::FirstPerson) {
        // Facing the tracked object's heading, looking level -- unless set in YAML.
        if (yaw_deg == kUnset) {
            coopa::scene::SceneObject* tracked = tracked_object_();
            yaw_deg = tracked && tracked->get_transform() ? tracked->get_transform()->transform().rotation_degrees().z
                                                          : tc->transform().rotation_degrees().z;
        }
        if (pitch_deg == kUnset) pitch_deg = 0.0f;
        smoothed_yaw_deg_ = yaw_deg;
        smoothed_pitch_deg_ = pitch_deg;
        return;
    }

    smoothed_target_ = resolve_target_();
    glm::vec3 offset = tc->transform().position() - smoothed_target_;
    float dist = glm::length(offset);

    if (distance < 0.0f) distance = glm::max(dist, min_distance);
    if (dist > 0.0001f) {
        if (yaw_deg == kUnset)   yaw_deg   = glm::degrees(std::atan2(offset.x, -offset.y));
        if (pitch_deg == kUnset) pitch_deg = glm::degrees(std::asin(glm::clamp(offset.z / dist, -1.0f, 1.0f)));
    } else {
        if (yaw_deg == kUnset)   yaw_deg   = 0.0f;
        if (pitch_deg == kUnset) pitch_deg = 0.0f;
    }
    pitch_deg = glm::clamp(pitch_deg, min_pitch_deg, max_pitch_deg);

    // The applied pose starts exactly at the raw seed -- no drag lag on frame one.
    snap_to_targets();
}

void CameraController::snap_to_targets() {
    // The pivot as well as the pose. Every caller writes `target` immediately before this and
    // means "be there now"; leaving the followed point to ease in at `follow_smoothing` instead
    // makes the camera slide in from wherever it used to orbit, over about a second, which reads
    // as the snap having silently not happened -- the pose is right the whole way and only the
    // point it is measured from is wrong.
    smoothed_target_    = resolve_target_();
    smoothed_yaw_deg_   = yaw_deg;
    smoothed_pitch_deg_ = pitch_deg;
    smoothed_distance_  = distance;
    // Dropped too: a collided radius from the old distance would pull the snapped pose straight
    // back in on the next frame, which looks exactly like the lag this is here to avoid.
    collision_distance_ = -1.0f;
}

void CameraController::update(float dt) {
    if (!owner) return;
    auto* tc = owner->get_transform();
    if (!tc) return;
    auto& t = tc->transform();

    if (mode == CameraControlMode::Orbit) {
        update_orbit_(t, dt);
    } else if (mode == CameraControlMode::FirstPerson) {
        update_first_person_(t, dt);
    } else {
        update_fly_(t, dt);
    }
}

glm::vec3 CameraController::resolve_target_() const {
    if (!tracker.empty() && scene) {
        if (auto* found = scene->find_object(tracker)) {
            if (auto* found_tc = found->get_transform()) {
                return glm::vec3(found_tc->get_world_matrix()[3]) + target_offset;
            }
        } else if (!warned_missing_tracker_) {
            std::cerr << "[toyengine] CameraController: tracker \"" << tracker
                       << "\" not found; falling back to target.\n";
            warned_missing_tracker_ = true;
        }
    }
    return target + target_offset;
}

void CameraController::update_orbit_(coopa::util::Transform& t, float dt) {
    glm::vec3 desired = resolve_target_();
    if (field_ && target_offset != glm::vec3(0.0f)) {
        // In a gravity field the offset is in the target's own frame (z along its up): a world
        // offset would point sideways, or into the ground, as the target moves round the centre.
        desired += glm::mat3(glm::cross(field_y_, field_up_), field_y_, field_up_) * target_offset - target_offset;
    }
    if (follow_smoothing <= 0.0f) {
        smoothed_target_ = desired;
    } else {
        float alpha = 1.0f - std::exp(-follow_smoothing * dt);
        smoothed_target_ += (desired - smoothed_target_) * alpha;
        // Same deadband reasoning as the movement_smoothing block below: finish the chase
        // once the error is sub-visible instead of ulp-walking forever.
        if (glm::length(desired - smoothed_target_) < 1e-4f) smoothed_target_ = desired;
    }

    // Zoom-coupled pitch (see the field's own doc) replaces manual pitch control entirely: a
    // round-world scene wants elevation to track how far the camera has zoomed out, not wherever the
    // last drag left it.
    const bool zoom_coupled_pitch =
        pitch_at_min_distance_deg != kUnset || pitch_at_max_distance_deg != kUnset;

    yaw_deg += mouse_delta.x * mouse_sensitivity * (invert_x ? -1.0f : 1.0f);
    yaw_deg += auto_rotate_deg_per_sec * dt;
    if (!zoom_coupled_pitch) pitch_deg += mouse_delta.y * mouse_sensitivity * (invert_y ? -1.0f : 1.0f);
    if (key_orbit_speed_deg_per_sec != 0.0f) {
        // WASD and the arrow keys add into the same two angles the mouse drives, so a scene can
        // offer both and they stay one camera rather than two fighting rigs. Clamped, not scaled:
        // pressing A and Left together is still one key's worth of turn.
        const float keys_x = glm::clamp(move_input.x + look_input.x, -1.0f, 1.0f);
        const float keys_y = glm::clamp(move_input.y + look_input.y, -1.0f, 1.0f);
        yaw_deg += keys_x * key_orbit_speed_deg_per_sec * dt * (invert_x ? -1.0f : 1.0f);
        if (!zoom_coupled_pitch) pitch_deg += keys_y * key_orbit_speed_deg_per_sec * dt * (invert_y ? -1.0f : 1.0f);
    }
    if (key_pan_speed != 0.0f && tracker.empty()) {
        // Slides the static target in the camera's own horizontal plane: right/left along the
        // current yaw (the same atan2(offset.x, -offset.y) convention start() derives yaw_deg
        // from, inverted to point from camera toward target), up/down along world Z. A tracked
        // camera is never panned -- it would just fight the follow back every frame.
        const float yaw_rad = glm::radians(yaw_deg);
        const glm::vec3 right(std::cos(yaw_rad), std::sin(yaw_rad), 0.0f);
        const glm::vec3 up(0.0f, 0.0f, 1.0f);
        target += (right * look_input.x + up * look_input.y) * key_pan_speed * dt;
    }
    if (scroll_input != 0.0f) {
        // A proportional notch moves a fraction of where the camera already is, so it is the
        // same gesture at either end of a range spanning orders of magnitude -- see the field's
        // own doc for why a fixed `zoom_speed` step cannot be.
        const float moved = zoom_proportional > 0.0f
            ? distance * std::pow(1.0f + zoom_proportional,
                                  -glm::clamp(scroll_input, -kMaxZoomNotchesPerFrame,
                                              kMaxZoomNotchesPerFrame))
            : distance - scroll_input * zoom_speed;
        distance = glm::clamp(moved, min_distance, max_distance);
    }

    if (zoom_coupled_pitch) {
        // Either end left at kUnset holds whatever pitch_deg already is (the seed transform's
        // start() derived it from, or the other end's explicit value) -- so a scene only has to
        // author the one end it cares about.
        const float lo = pitch_at_min_distance_deg != kUnset ? pitch_at_min_distance_deg : pitch_deg;
        const float hi = pitch_at_max_distance_deg != kUnset ? pitch_at_max_distance_deg : pitch_deg;
        pitch_deg = glm::mix(lo, hi, zoom_curve_t_(distance));
    }
    pitch_deg = glm::clamp(pitch_deg, min_pitch_deg, max_pitch_deg);

    // Drag: yaw_deg/pitch_deg/distance above are the raw targets input just set;
    // smoothed_* is what's actually applied below, chasing those targets at a rate
    // set by movement_smoothing. At 0, retention is 0 and the branch below is
    // skipped entirely, so smoothed_* == raw every frame -- bit-for-bit the
    // original undamped behavior, not merely a fast approximation of it.
    float retention = glm::clamp(movement_smoothing, 0.0f, 1.0f) * kMaxMovementRetention;
    if (retention <= 0.0f) {
        smoothed_yaw_deg_   = yaw_deg;
        smoothed_pitch_deg_ = pitch_deg;
        smoothed_distance_  = distance;
    } else {
        // retention is "fraction of error remaining after one kSmoothingReferenceFps-
        // rate frame"; raising it to (dt * rate) generalizes that to the actual dt,
        // the same trick follow_smoothing's exp(-rate*dt) uses, just parameterized as
        // a 0..1 knob instead of a raw per-second rate.
        float alpha = 1.0f - std::pow(retention, dt * kSmoothingReferenceFps);
        smoothed_yaw_deg_   += (yaw_deg - smoothed_yaw_deg_) * alpha;
        smoothed_pitch_deg_ += (pitch_deg - smoothed_pitch_deg_) * alpha;
        smoothed_distance_  += (distance - smoothed_distance_) * alpha;
        // Deadband: an exponential chase never finishes on its own -- once the remaining
        // error is far below anything visible, float rounding turns the update into a
        // perpetual ulp-scale walk of the pose, and that micro-creep re-rasterizes the
        // scene minutely differently every frame FOREVER after input stops, keeping every
        // temporal filter downstream (AO accumulation, SSGI, edge antialiasing) churning
        // at rest. Snap to the target once the error is sub-visible so rest is rest.
        if (std::abs(yaw_deg   - smoothed_yaw_deg_)   < 1e-3f) smoothed_yaw_deg_   = yaw_deg;
        if (std::abs(pitch_deg - smoothed_pitch_deg_) < 1e-3f) smoothed_pitch_deg_ = pitch_deg;
        // The distance snap is RELATIVE: at large orbit distances a float32 ulp exceeds any
        // absolute threshold, so the chase increment rounds to nothing while the error still
        // sits above the deadband -- the distance then quantizes ulp by ulp forever instead
        // of converging, which reads as camera jitter. 1e-5 of the distance is ~80x a float
        // ulp (so the snap is reachable) and far below a pixel at any orbit radius.
        if (std::abs(distance  - smoothed_distance_)  <
            std::max(1e-4f, std::abs(distance) * 1e-5f)) smoothed_distance_ = distance;
    }

    float e = glm::radians(smoothed_pitch_deg_);
    float phi = glm::radians(smoothed_yaw_deg_);
    glm::vec3 offset(
        smoothed_distance_ * std::cos(e) * std::sin(phi),
        -smoothed_distance_ * std::cos(e) * std::cos(phi),
        smoothed_distance_ * std::sin(e));

    // In a gravity field the orbit is measured in the target's own frame (up away from the pull).
    glm::mat3 frame(1.0f);
    const bool field = field_frame_(smoothed_target_, frame);
    if (field) offset = frame * offset;

    float applied = smoothed_distance_;
    if (collide && !tracker.empty() && smoothed_distance_ > 1e-4f) {
        const float allowed = collision_limit_(smoothed_target_, offset / smoothed_distance_, smoothed_distance_);
        if (collision_distance_ < 0.0f) {
            collision_distance_ = allowed; // first frame: no easing in from a clipped view
        } else {
            const float rate = allowed < collision_distance_ ? collision_in_speed : collision_out_speed;
            if (rate <= 0.0f) {
                collision_distance_ = allowed;
            } else {
                collision_distance_ += (allowed - collision_distance_) * (1.0f - std::exp(-rate * dt));
                if (std::abs(allowed - collision_distance_) < 1e-4f) collision_distance_ = allowed;
            }
        }
        applied = collision_distance_;
    } else {
        collision_distance_ = -1.0f;
    }
    if (smoothed_distance_ > 1e-4f) offset *= applied / smoothed_distance_;

    // Elevation of the VIEW, which is the orbit's own elevation only while the camera looks at
    // the target. Tilting a further 90 degrees puts the view perpendicular to the camera's up
    // vector -- that is the surface tangent, by definition -- so the whole "look at the target
    // vs look at the horizon" blend is this one subtraction.
    const float look_x = 90.0f * (1.0f + tangent_amount_()) - smoothed_pitch_deg_;

    t.set_position(smoothed_target_ + offset);
    if (field) {
        t.set_rotation_quat(glm::quat_cast(frame) *
                            glm::quat(glm::radians(glm::vec3(look_x, 0.0f, smoothed_yaw_deg_))));
        return;
    }
    t.set_rotation(glm::vec3(look_x, 0.0f, smoothed_yaw_deg_));
}

float CameraController::tangent_amount_() const {
    if (tangent_at_min_distance == kUnset && tangent_at_max_distance == kUnset) return 0.0f;
    // Either end left at kUnset means "no tilt at that end", so a scene only has to author the
    // one it cares about -- the same convenience the pitch pair above offers.
    const float lo = tangent_at_min_distance != kUnset ? tangent_at_min_distance : 0.0f;
    const float hi = tangent_at_max_distance != kUnset ? tangent_at_max_distance : 0.0f;
    // Driven by the SMOOTHED distance, so the view swings with the zoom instead of snapping
    // ahead of it (pitch gets the same treatment one step later, through smoothed_pitch_deg_).
    return glm::clamp(glm::mix(lo, hi, zoom_curve_t_(smoothed_distance_)), 0.0f, 1.0f);
}

float CameraController::zoom_curve_t_(float at_distance) const {
    // The band the two zoom-coupled curves are measured over: `zoom_curve_*_distance` when a
    // scene (or a system fitting the rig per target) authors one, the whole zoom range
    // otherwise. 0 is the `*_at_min_distance` end, 1 the `*_at_max_distance` one.
    const bool banded = zoom_curve_near_distance != kUnset || zoom_curve_far_distance != kUnset;
    if (banded) {
        const float near_d = zoom_curve_near_distance != kUnset ? zoom_curve_near_distance : min_distance;
        const float far_d  = zoom_curve_far_distance != kUnset ? zoom_curve_far_distance : max_distance;
        // A collapsed band has nothing to interpolate over, and holds the max end -- the
        // uncoupled look, which is what a target with no band wants. See the field's own doc.
        if (far_d <= near_d) return 1.0f;
        return glm::clamp((at_distance - near_d) / (far_d - near_d), 0.0f, 1.0f);
    }
    return max_distance > min_distance
        ? glm::clamp((at_distance - min_distance) / (max_distance - min_distance), 0.0f, 1.0f)
        : 0.0f;
}

bool CameraController::field_frame_(const glm::vec3& target, glm::mat3& out) {
    auto* physics = scene ? dynamic_cast<coopa::physx::system::PhysicsSystem*>(scene->find_system("Physics")) : nullptr;
    if (!physics || physics->world().gravity_source_count() == 0) {
        field_ = false;
        return false;
    }
    const glm::vec3 up = physics->world().up_at(target);
    if (!field_) {
        field_up_ = up;
        field_y_ = glm::vec3(0.0f, 1.0f, 0.0f);
    }
    glm::vec3 fy = glm::rotation(field_up_, up) * field_y_;   // carried along with the target
    fy -= up * glm::dot(fy, up);
    if (glm::length(fy) < 1e-4f) fy = std::abs(up.x) < 0.9f ? glm::vec3(1, 0, 0) - up * up.x : glm::vec3(0, 1, 0) - up * up.y;
    fy = glm::normalize(fy);
    field_ = true;
    field_up_ = up;
    field_y_ = fy;
    out = glm::mat3(glm::cross(fy, up), fy, up);
    return true;
}

float CameraController::collision_limit_(const glm::vec3& target, const glm::vec3& dir, float distance) const {
    if (!scene) return distance;
    auto* physics = dynamic_cast<coopa::physx::system::PhysicsSystem*>(scene->find_system("Physics"));
    if (!physics) return distance;
    coopa::scene::SceneObject* tracked = tracked_object_();
    coopa::physx::system::PhysicsSystem::QueryFilter filter;
    filter.include_triggers = false;
    if (tracked) {
        filter.ignore_rigidbody = tracked->get_component<coopa::physx::components::RigidbodyComponent>();
        filter.predicate = [tracked](const coopa::physx::components::Collider& c) {
            for (const coopa::scene::SceneObject* o = c.owner; o; o = o->parent())
                if (o == tracked) return false;
            return true;
        };
    }
    coopa::physx::system::PhysicsSystem::RaycastHit hit;
    if (!physics->sphere_cast(target, collision_radius, dir, distance, hit, filter)) return distance;
    return std::clamp(hit.distance, 0.0f, distance);
}

void CameraController::update_first_person_(coopa::util::Transform& t, float dt) {
    (void)dt;
    yaw_deg += mouse_delta.x * mouse_sensitivity * (invert_x ? -1.0f : 1.0f);
    pitch_deg += mouse_delta.y * mouse_sensitivity * (invert_y ? -1.0f : 1.0f);
    const float limit = std::clamp(first_person_pitch_limit, 0.0f, 89.0f);
    pitch_deg = glm::clamp(pitch_deg, -limit, limit);
    // No movement_smoothing here: first-person look lag reads as input latency.
    smoothed_yaw_deg_ = yaw_deg;
    smoothed_pitch_deg_ = pitch_deg;

    glm::vec3 eye = target;
    if (coopa::scene::SceneObject* tracked = tracked_object_()) {
        if (auto* ttc = tracked->get_transform()) {
            eye = glm::vec3(ttc->get_world_matrix()[3]);
            if (auto* character = tracked->get_component<CharacterController>()) {
                character->set_facing_yaw(yaw_deg);
            } else {
                glm::vec3 r = ttc->transform().rotation_degrees();
                r.z = yaw_deg;
                ttc->transform().set_rotation(r);
            }
        }
    }
    t.set_position(eye + glm::vec3(0.0f, 0.0f, eye_height) + target_offset);
    t.set_rotation(glm::vec3(90.0f - pitch_deg, 0.0f, yaw_deg));
}

void CameraController::update_fly_(coopa::util::Transform& t, float dt) {
    const glm::vec3 pos = t.position();

    // The axis a fly camera yaws about: world +Z on a flat world, and the LOCAL up at the camera
    // in a gravity field.
    //
    // Both turns are applied about the camera's OWN axes rather than written as a world Euler
    // triple. In a field whose up is not world +Z, world +Z and world +X are nowhere near the
    // camera's up and right, so a world-Euler turn swings and rolls the view in directions
    // unrelated to the screen -- the mouse moves the camera, but not toward what you are
    // looking at.
    //
    // The pose itself is never CONVERTED, only turned. Converting it would mean reading the
    // authored Transform through whatever frame happened to exist on frame zero, and on a scene
    // whose floating origin rebases that frame (planetoy's `src/orrery`) frame zero is exactly
    // when it is least settled. Applying deltas about the right axes needs no such reading, so a
    // scene that aimed its fly camera with a Transform rotation keeps the shot it chose.
    glm::mat3 frame(1.0f);
    const bool in_field = field_frame_(pos, frame);
    const glm::vec3 up = in_field ? glm::normalize(frame[2]) : glm::vec3(0.0f, 0.0f, 1.0f);

    // The mouse turns a fly camera as it turns an orbit one, in the same units and with the same
    // two inversion flags -- a free camera that has to be steered with the ARROW keys while the
    // other hand is on WASD is one nobody can fly. The keys still work and add into the same two
    // turns, so a scene may offer both; they are one camera, not two fighting rigs.
    // NEGATED, both terms. A positive rotation about `up` is counter-clockwise seen from above
    // -- a LEFT turn -- so feeding the mouse's rightward delta straight in steers the wrong way,
    // and so does the Right arrow. The sign belongs here rather than on either input because the
    // two add into one turn and have to agree about which way is right.
    const float yaw = -(mouse_delta.x * mouse_sensitivity * (invert_x ? -1.0f : 1.0f)
                        + look_input.x * look_speed_deg_per_sec * dt);
    float pitch = -mouse_delta.y * mouse_sensitivity * (invert_y ? -1.0f : 1.0f)
                  + look_input.y * look_speed_deg_per_sec * dt;

    glm::mat4 world = t.get_world_matrix();
    glm::vec3 right   = glm::normalize(glm::vec3(world[0]));
    glm::vec3 forward = -glm::normalize(glm::vec3(world[2])); // Blender: looks down local -Z

    // Stop just short of the poles. Straight up, the yaw axis and the view coincide and the
    // heading becomes undefined, which reads as the camera spinning on the spot.
    const float elevation =
        glm::degrees(std::asin(glm::clamp(glm::dot(forward, up), -1.0f, 1.0f)));
    pitch = glm::clamp(pitch, -89.0f - elevation, 89.0f - elevation);

    if (yaw != 0.0f || pitch != 0.0f) {
        // Yaw about the frame's up and pitch about the camera's OWN right, which is the
        // construction every first-person camera uses: the two compose without accumulating
        // roll, so the horizon stays where it is.
        const glm::quat turn = glm::angleAxis(glm::radians(yaw), up)
                               * glm::angleAxis(glm::radians(pitch), right);
        t.set_rotation_quat(glm::normalize(turn * t.rotation_quat()));
        world   = t.get_world_matrix();
        right   = glm::normalize(glm::vec3(world[0]));
        forward = -glm::normalize(glm::vec3(world[2]));
    }

    // After the turn, so a key pressed this frame moves the way the camera is looking this frame
    // rather than the way it was looking last one.
    glm::vec3 moved = pos;
    moved += right * move_input.x * move_speed * dt;
    moved += forward * move_input.y * move_speed * dt;
    // Up is the FRAME's, not the camera's: rising should leave the ground behind whatever the
    // view is pitched at, which is what every flying camera means by up.
    moved += up * move_input.z * move_speed * dt;
    t.set_position(moved);
}

} // namespace scene
} // namespace toy
