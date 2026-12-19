# editor/anim

The animation Timeline's model: one clip file, and posing a live rig from it.

| File | Purpose |
|---|---|
| [`clip_model.h`](clip_model.h) | The editor's model of one animation clip file (toy::anim's YAML schema) and its undo. |
| [`clip_pose.h`](clip_pose.h) | Poses a live rig at a time — the Timeline's preview in edit mode, where no Animator is running. |

The Timeline panel itself is `../app/ui/timeline.cpp`. Clip authoring from the asset side is
the `create-animation` skill.

**Two kinds of rig, two models.** `ClipModel` and the property Timeline address a rig made of
SceneObjects under an `Animator` (`TimelinePanel::rig_of_()` finds exactly that). A character on
a `toy::rig::Rig` + `SkeletalAnimator`, whose bones are not SceneObjects, is posed and keyed
through [`bone_clip_model.h`](bone_clip_model.h) instead: Pose Mode
(`EditorApp::pose_target_of_()` resolves the Rig at or above the selection) switches the Timeline
to the bone dope sheet (`TimelinePanel::draw_bone_timeline_()`), whose clip menu makes a new
clip, and `I` keys the selected bones -- making the character's first clip when it has none.
Pose and key edits share one undo timeline (`EditorApp::pose_undo_()`).
