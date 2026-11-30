#version 450

// One skinned draw of the frame: its mesh skinned with this frame's and last frame's bones. The
// pipeline's vertex input reads the draw's own layout; locations 5 and 7 repeat 4 and 6 when the
// mesh has no 5th to 8th influences (extra_count 0).
layout(location = 0) in vec3 position;
layout(location = 4) in vec4 weights;
layout(location = 5) in vec4 extra_weights;
layout(location = 6) in uvec4 joints;
layout(location = 7) in uvec4 extra_joints;
layout(location = 0) out vec4 previous_clip;

layout(std430, binding = 0, row_major) readonly buffer CurrentPose {
    mat4x3 bones[];
} current_pose;
layout(std430, binding = 1, row_major) readonly buffer PreviousPose {
    mat4x3 bones[];
} previous_pose;
layout(std140, binding = 2, row_major) uniform Transforms {
    mat4 current_view_projection;
    mat4 previous_view_projection;
    vec4 unused_current_origin;
    vec4 unused_previous_origin;
    vec2 extent;
    vec2 jitter;
} transforms;
layout(push_constant) uniform Draw {
    vec4 current_origin;
    vec4 previous_origin;
    uint current_base;   // first bone of this draw in CurrentPose
    uint previous_base;  // first bone of this draw in PreviousPose
    uint current_count;
    uint previous_count;
    uint joint_count;
    uint extra_count;
    uint depth_tolerance;
} draw;

void blend_joint(vec4 local, uint joint, float weight, inout vec3 current, inout vec3 previous) {
    if (weight != 0 && joint < draw.current_count && joint < draw.previous_count) {
        current += (current_pose.bones[draw.current_base + joint] * local) * weight;
        previous += (previous_pose.bones[draw.previous_base + joint] * local) * weight;
    }
}

void main() {
    vec4 local = vec4(position, 1);
    vec3 current = vec3(0);
    vec3 previous = vec3(0);
    for (uint i = 0; i < draw.joint_count; ++i) {
        blend_joint(local, joints[i], weights[i], current, previous);
    }
    for (uint i = 0; i < draw.extra_count; ++i) {
        blend_joint(local, extra_joints[i], extra_weights[i], current, previous);
    }
    gl_Position = transforms.current_view_projection * vec4(current + draw.current_origin.xyz, 1);
    previous_clip =
        transforms.previous_view_projection * vec4(previous + draw.previous_origin.xyz, 1);
    // Match Zelda's [-1, 1] clip depth before Vulkan rasterization.
    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;
}
