[Editor manual](README.md) > Characters

A character is a **rig** (a skeleton of named bones) with meshes that follow it. This page goes
from an empty scene to an animated character with clothes, hair and IK, in the order you would
build one.

![The starter character standing in the viewport with its skeleton drawn over the body and the
Add Character panel open at the bottom left](../images/editor/character_starter.jpg)

*A character straight from **Add > Character**: the body, its skeleton drawn over it, and the
panel that sets its size.*

## Add a starter character

1. Click **Add** in the viewport header.
2. Choose **Character**.

A simple humanoid appears at the 3D cursor, standing with its arms held out from its sides so
clothes can be fitted round the body. It is made to be reshaped:

- The body is built only from four-sided faces, with a ring of edges around every limb on both
  sides of each joint, so [loop cuts](modeling.md) work anywhere on it.
- The two halves mirror each other exactly, and a row of vertices runs down the middle. Turn
  on X symmetry in Edit Mode and shape one side.
- The skeleton has named, mirrored bones (`upper_arm_l` and `upper_arm_r`, and so on), and the
  body already follows it.

The **Add Character** panel at the bottom left sets the **Height**, **Width** and **Depth**
until your next edit.

The character is two objects in the **Hierarchy**: the character itself, which holds the
skeleton, and a `body` under it, which holds the mesh. Select `body` and press **Tab** to edit
the mesh. Select the character and press **Tab** to edit the skeleton.

> [!NOTE]
> Every object you add with **Add > Mesh** gets a mesh of its own, so editing one cube never
> changes another.

## Build or change a skeleton

![The skeleton in Edit Mode with two new mirrored bones extruded from the head and the bone
sidebar open on the right](../images/editor/character_rig_edit.jpg)

*Edit Mode on the character: a mirrored pair extruded from the head with **Shift+E**.*

To start a skeleton from nothing, choose **Add > Armature**. It makes one bone and opens it for
editing. To change an existing skeleton, select the character and press **Tab**.

| Do this | With |
|---|---|
| Add a bone at the 3D cursor | **Shift+A** |
| Extrude a bone from the selected tail | **E** |
| Extrude a mirrored pair | **Shift+E** |
| Move, rotate or scale the selected ends | **G**, **R**, **S** |
| Roll a bone around its length | **Ctrl+R** |
| Delete the selected bones | **X** |
| Open the Armature menu | **W** |
| Show the bone sidebar | **N** |

The sidebar renames the active bone and sets its parent, ends and roll. Renaming a bone also
renames it in every clip, IK setup and attachment that uses it, and in every mesh that follows
it, so nothing comes loose.

### Keep the two sides the same

Bones are paired by name. A name that ends in `_l` or `_r` (or `.L` / `.R`, or `_left` /
`_right`) has a partner on the other side; `_l` is the side on negative X.

- **Shift+E** extrudes a named pair in one step and turns **X-Axis Mirror** on, so moving one
  tip moves the other.
- **W > Auto-Name Left/Right** adds `_l` or `_r` to the selected bones that stand off the
  centre line and have no side in their name yet.
- **W > Symmetrize (+X to -X)** and **Symmetrize (-X to +X)** copy the selected bones onto the
  other side, making the partners that are missing.
- **W > Flip Names** swaps `_l` and `_r` on the selected bones.

Skeletons stay visible outside Edit Mode. To hide them, open the viewport's overlays and turn
off **Bones**.

## Make a mesh follow the skeleton

1. Select the mesh.
2. Hold **Shift** and select the character (or the armature) too.
3. Choose **Object > Parent > Bind to Rig with Automatic Weights**.

The mesh moves under the character in the **Hierarchy** and bends with its bones. It stays
exactly where it was in the viewport.

![Weight Paint on the body with the right upper arm's weights shown as a heat map and the
Vertex Groups panel listing one group per bone](../images/editor/character_weight_paint.jpg)

*Weight Paint: red follows the picked bone fully, blue not at all.*

To adjust how much each bone pulls on the mesh, select the mesh and switch to
[Weight Paint](sculpt-and-paint.md#paint-weights):

- The skeleton is drawn over the mesh, with the bone being painted highlighted.
  **Ctrl+Shift+click** a bone to paint that bone's weights.
- With symmetry on, a stroke on one arm paints the other arm for its own bone.
- **Lock** in the **Vertex Groups** panel protects the selected bone's weights from strokes.
- **Weights > Transfer from Body** copies the weights of the body under a garment onto it.

A rigid part such as a sword or a hat needs no weights:

1. Select the part.
2. Hold **Shift** and select the character too.
3. Choose **Object > Parent > Bone**, then the bone it should ride.

## Add clothes

![Cloth Paint on a skirt, blue along the waistband where it is pinned and red at the hem where
it hangs free](../images/editor/character_cloth_paint.jpg)

*Cloth Paint on a new garment: pinned at the waistband, free at the hem.*

1. Model the garment around the character, or add a mesh and shape it.
2. Select the garment, hold **Shift** and select the character too.
3. Choose **Object > Parent > Make Garment (Cloth)**.

The garment now follows the body under it, moves as cloth, and opens in **Cloth Paint**. There
you paint how it behaves. Pick what to paint in the **Cloth Paint** panel on the right:

| Paint | To set |
|---|---|
| **Max Distance** | How far, in metres, the cloth may move away from the body's pose. Zero follows the body exactly. |
| **Backstop Distance** and **Backstop Radius** | A cushion that keeps the cloth from sinking into the body. |
| **Anim Drive** | How strongly the cloth is pulled back toward the body's pose, from 0 to 1. |

The **Cloth** menu works on the whole garment at once: **Set Value**, **Smooth**, **Gradient**
(from **Gradient Low** to the brush **Value** along a direction), **Mirror** and **Copy From**
another channel.

### See the cloth move

![The skirt hanging and simulating in the viewport with wire capsules drawn around the legs and
hips](../images/editor/character_cloth_preview.jpg)

*The preview: the garment simulates, and the wire capsules are what it collides with.*

1. In Cloth Paint, choose **Cloth > Preview Simulation**.
2. Play or scrub the [Timeline](animation.md) to move the body under the garment.

The paint is saved, and the garment simulates in the viewport without pressing Play. The wire
capsules show the shapes the cloth is kept off. To paint again, select the garment and click
**Paint Cloth Channels** in its **CharacterCloth** section. To stop the preview without
painting, turn off **Cloth Simulation** in the viewport's overlays.

## Add hair

![Hair growing from a cap on the character's head](../images/editor/character_hair.jpg)

*Hair grown from a small cap that rides the head bone.*

1. Select the mesh the hair should grow from: the body, or a separate cap on the head.
2. Choose **Object > Add Hair**.
3. Shape the hair in the **Hair** section of the panel on the right: how thick, how long, how
   much it droops, curls and clumps.

To steer the hair by hand, click **Add Guide** in the same section and draw a curve from the
scalp outward; the strands near it follow it. **Mirror Guides** adds the mirror image of every
guide, and **Lengthen Guides** and **Shorten Guides** resize them all at once.

## Make a limb reach with IK

IK (inverse kinematics) lets you place a hand or a foot and have the rest of the limb bend to
get it there.

![The character with its right arm raised toward a labelled target, and labelled targets and
poles for both arms](../images/editor/character_ik.jpg)

*The right hand follows its raised target, with no Play needed. Targets are marked with a
diamond and poles with a ring, each labelled and joined to the bone it steers.*

1. Select the character and switch to **Pose Mode**.
2. Click the bone that should reach, such as a hand or a foot.
3. Press **W** and choose **Add IK to Bone**.
4. Switch back to **Object Mode** and move the new target object.

Two objects appear under the character: a **target** the bone reaches for, and a **pole** that
the elbow or knee bends toward. Move either one and the limb follows straight away.

- **W > Mirror IK to Other Side** gives the opposite limb the same setup.
- **W > Bake IK to Clip** turns the IK motion into keys on every frame of the open clip.

In the panel on the right, bones are chosen from a list of the character's own bones, and
targets from a list of the objects under it. The same lists appear for a **FootIK** section's
legs and a **Ragdoll** section's bones.

## Animate the character

![Pose Mode with the head turned and the Timeline below showing one row per bone with keys at
three frames](../images/editor/character_pose_timeline.jpg)

*Pose Mode: each keyed bone has a row in the Timeline.*

1. Select the character and switch to **Pose Mode**.
2. Click a bone and press **R** to rotate it (or **G** to move it, **S** to scale it).
3. Press **I** to key the selected bones at the playhead.
4. Move the playhead, pose again, and press **I** again.

The first key makes the character's first clip. To start another, open the clip menu at the
left of the Timeline and choose **New Clip**.

| Do this | With |
|---|---|
| Key the selected bones | **I** |
| Key every pose as you confirm it | **Auto-Key** in the Timeline |
| Put the selected bones back to rest | **Alt+G**, **Alt+R**, **Alt+S** |
| Copy and paste a pose | **Ctrl+C**, **Ctrl+V** |
| Mirror the pose onto the other side | **Ctrl+M** |
| Open the Pose menu | **W** |
| Undo a pose or a key | **Ctrl+Z** |

## Try the example scene

Open `scenes/animation/character_authoring_demo` from the **Assets** panel. It holds one
character made with every step on this page: a reshaped starter body, a skirt, hair, IK on both
hands and a short clip.

---

Sources: `src/editor/app/editor_app.cpp`, `src/editor/app/editor_app.h`, `src/editor/app/ui/viewport_chrome.cpp`,
`src/editor/app/ui/weights.cpp`, `src/editor/app/ui/paint.cpp`, `src/editor/app/ui/timeline.cpp`,
`src/editor/app/ui/curve_pen.cpp`, `src/editor/app/ui/mesh_tools.cpp`, `src/editor/mesh/character_base.h`,
`src/editor/rig/rig_edit_ops.h`, `src/editor/schema/component_schema.cpp`

Previous: [Animation](animation.md) | Next: [UI designer](ui-designer.md)
