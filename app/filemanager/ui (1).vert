#version 450
// A shape's corner: where it sits in pixels from the viewport's top left, its colour, its texture coordinate, where it
// is from its shape's centre with the shape's half size, and what the shape is (ui.frag).
layout(location = 0) in vec2 a_position;
layout(location = 1) in vec4 a_color;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_local;
layout(location = 4) in vec4 a_param;
layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_uv;
layout(location = 2) out vec4 v_local;
layout(location = 3) out vec4 v_param;
// Pixels to clip space: scaled by xy, then moved by zw.
layout(push_constant) uniform Push { vec4 to_clip; } pc;

void main()
{
	gl_Position = vec4(a_position * pc.to_clip.xy + pc.to_clip.zw, 0.0, 1.0);
	v_color = a_color;
	v_uv = a_uv;
	v_local = a_local;
	v_param = a_param;
}
