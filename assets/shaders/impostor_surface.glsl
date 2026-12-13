// impostor_surface.glsl -- an instanced object seen from far off, as one quad per instance.
//
// The mesh is a unit quad and nothing of it is drawn where it was authored: each corner is
// placed from the INSTANCE's matrix. The matrix's translation is where the object stands, its
// +Z the object's own up, its +X the way the object faces, and the lengths of its axes the
// object's scale. The quad stands on the up axis and turns about it to face the camera, so an
// upright thing stays upright.
//
// Seen from above, a quad standing straight up is foreshortened into a sliver while the round
// thing it pictures would not be. So the quad also leans back about its own middle, by
// IMPOSTOR_LEAN of the camera's elevation over the object's horizon: enough that a canopy seen
// from a hill is still about as tall as it is wide, and short of facing the camera outright,
// which would stand a trunk seen from overhead up at its full length. Leaning about the middle
// keeps the picture's centre where the object's is.
//
// What it wears is an atlas baked from the object's own meshes (toyengine/instance/impostor.h):
// a row of pictures taken from evenly spaced directions around the up axis, picture 0 from the
// object's +X. Each instance shows the picture taken from nearest the camera's direction about
// ITS OWN up axis and facing, so walking round an object shows its other sides and two
// instances turned differently show different sides. The picture is chosen per instance, in
// the vertex stage, and the choice snaps from one to the next.
//
// The quad hangs at the FRONT of the object rather than through its middle: each corner is drawn
// back toward the camera along its own line of sight by the object's half width. That moves
// nothing on the screen, and it puts a wide object in front of a narrow one standing inside it
// -- a canopy in front of the trunk that runs up into it -- where two quads through one axis
// would lie in one plane and fight.
//
// The atlas is the material's albedo map (colour, with coverage in alpha: the material is
// CUTOUT) and its normal map. The normals are stored in the picture's own frame -- x to the
// viewer's right, y up, z toward the viewer -- which is exactly the tangent frame this hook
// hands the backbone (tangent = the quad's right, normal = out of the quad's face), so the stock
// fragment stage's normal-map decode lights the quad as the mesh's visible surface.
//
// shader_params (gfx_params), all from the bake:
//
//   x = half width  -- half the quad's width, in the object's own units
//   y = height      -- the quad's height, in the object's own units
//   z = pivot       -- where the quad's bottom edge sits on the up axis, object units
//   w = views       -- how many pictures the atlas row holds
//
// An impostor casts no shadow, so there are no shadow entry points.

#ifdef GFX_SURFACE_VERTEX
/// The share of the camera's elevation the quad leans back by: 0 stands it straight up at any
/// height, 1 faces it at the camera outright.
const float IMPOSTOR_LEAN = 0.6;

void gfx_surface_vertex(inout GfxSurfaceVertex v) {
    const float tau = 6.28318530717959;

    vec3 origin = v.model[3].xyz;
    vec3 axis_x = v.model[0].xyz;
    vec3 axis_z = v.model[2].xyz;
    float scale_up = max(length(axis_z), 1e-6);
    float scale_across = 0.5 * (length(axis_x) + length(v.model[1].xyz));
    vec3 up = axis_z / scale_up;

    // The object's own facing, squared to its up.
    vec3 own_x = axis_x - up * dot(axis_x, up);
    float own_len = length(own_x);
    own_x = own_len > 1e-6 ? own_x / own_len : normalize(cross(up, vec3(0.0, 1.0, 0.0)) + vec3(1e-6, 0.0, 0.0));
    vec3 own_y = cross(up, own_x);

    // The way to the camera, flattened onto the plane the object stands on.
    vec3 to_camera = camera.camera_pos - origin;
    vec3 toward = to_camera - up * dot(to_camera, up);
    float toward_len = length(toward);
    toward = toward_len > 1e-4 ? toward / toward_len : own_x;
    vec3 right = cross(up, toward);

    // The picture taken from nearest that way round the object.
    float views = max(gfx_params.w, 1.0);
    float angle = atan(dot(toward, own_y), dot(toward, own_x));
    float view = mod(floor(angle / tau * views + 0.5), views);

    // How far the quad leans back: the camera's height over the object's horizon, in part.
    float lean = asin(clamp(dot(to_camera, up) / max(length(to_camera), 1e-6), -1.0, 1.0)) * IMPOSTOR_LEAN;
    vec3 quad_up = up * cos(lean) - toward * sin(lean);
    vec3 quad_normal = toward * cos(lean) + up * sin(lean);

    float across = v.uv.x - 0.5;   // -0.5 at the quad's left edge .. 0.5 at its right
    float rise = 0.5 - v.uv.y;     // -0.5 at its bottom edge .. 0.5 at its top
    float half_width = gfx_params.x * scale_across;
    vec3 middle = origin + up * ((gfx_params.z + 0.5 * gfx_params.y) * scale_up);
    vec3 corner = middle + right * (across * 2.0 * half_width) + quad_up * (rise * gfx_params.y * scale_up);
    vec3 sight = camera.camera_pos - corner;
    float sight_len = length(sight);
    // Never past the camera: an object the camera stands inside is not drawn as its impostor.
    v.position_ws = corner + sight * (min(half_width, 0.5 * sight_len) / max(sight_len, 1e-6));
    v.normal_ws = quad_normal;
    v.tangent_ws = right;
    v.uv = vec2((view + v.uv.x) / views, v.uv.y);
}
#endif
