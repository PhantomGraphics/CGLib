#version 450
layout(location=0) in vec4 clip;
layout(location=1) in vec4 color;
layout(location=2) in vec2 uv;
layout(location=0) out vec4 tint;
layout(location=1) out vec2 texCoord;
void main(){ gl_Position=clip; tint=color; texCoord=uv; }
