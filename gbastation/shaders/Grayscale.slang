#version 450
#pragma parameter STRENGTH "灰度强度" 1.0 0.0 1.0 0.05
layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 MVP;
    float STRENGTH;
} params;
#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 uv;
void main() {
    gl_Position = vec4(Position.xy * 2.0 - 1.0, 0.0, 1.0);
    uv = TexCoord;
}
#pragma stage fragment
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 2) uniform sampler2D Source;
void main() {
    vec3 rgb = texture(Source, uv).rgb;
    float gray = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    color = vec4(mix(rgb, vec3(gray), params.STRENGTH), 1.0);
}
