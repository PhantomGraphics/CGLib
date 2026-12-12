#version 450
layout(binding=0) uniform sampler2D image;
layout(location=0) in vec4 tint;
layout(location=1) in vec2 texCoord;
layout(location=0) out vec4 result;
void main(){ result=texture(image,texCoord)*tint; result.rgb*=result.a; }
