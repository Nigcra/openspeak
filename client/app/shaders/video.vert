#version 440

// A rectangle that fills the viewport, which is where the picture goes.
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 corner;
layout(location = 0) out vec2 v_uv;

void main() {
    v_uv = corner;
    gl_Position = vec4(position, 0.0, 1.0);
}
