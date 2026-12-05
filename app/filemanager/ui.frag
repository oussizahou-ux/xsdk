#version 450
// A rounded rectangle, filled or a ring, with an edge as soft as asked, drawn in a colour, which a texture may shape.
//   v_local.xy  the pixel's distance from the shape's centre, v_local.zw the shape's half width and height
//   v_param.x   the corner radius        v_param.y  the ring's width, 0 for a filled shape
//   v_param.z   the edge's softness in pixels (1 is a clean edge; a big one makes a halo)
//   v_param.w   0 the colour alone, 1 an icon: the texture's red is the colour's alpha, 2 a picture: the texture's colours,
//               3 a picture with its own alpha
layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec4 v_local;
layout(location = 3) in vec4 v_param;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_tex;

void main()
{
	// The distance to the rounded rectangle's edge, negative inside.
	vec2 q = abs(v_local.xy) - (v_local.zw - vec2(v_param.x));
	float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - v_param.x;
	float soft = max(v_param.z, 1.0);
	float fill = clamp(0.5 - d / soft, 0.0, 1.0);
	float hole = clamp(0.5 - (d + v_param.y) / soft, 0.0, 1.0);
	float shape = fill - hole * step(0.001, v_param.y);

	vec4 t = texture(u_tex, v_uv);
	float icon = step(0.5, v_param.w) - step(1.5, v_param.w);
	float picture = step(1.5, v_param.w);
	float with_alpha = step(2.5, v_param.w);
	float alpha = v_color.a * shape * mix(1.0, t.r, icon) * mix(1.0, t.a, with_alpha);
	vec3 rgb = mix(v_color.rgb, v_color.rgb * t.rgb, picture);
	o_color = vec4(rgb, alpha);
}
