#version 450
layout(std140,binding=1) uniform Uniforms {
    mat4 vp; mat4 inverseVP; mat4 reflectionVP;
    vec4 eye; vec4 domain; vec4 color; vec4 absorption; vec4 flags; uvec4 grid; mat4 model;
} u;
layout(binding=2) uniform sampler2D reflectionImage;
layout(binding=3) uniform sampler2D sceneImage;
layout(binding=4) uniform sampler2D sceneDepth;
layout(location=0) in vec3 world;
layout(location=1) in vec3 normal;
layout(location=0) out vec4 outColor;
// The surface seen from under water: Snell's window shows what lies above, everything outside it is total internal reflection
// (the deep water colour), and the whole lot fades with the distance travelled through the water.
vec4 underside(vec3 n, vec3 v, vec2 uv) {
    const float eta=1.333;
    float cosWater=max(dot(-n,v),0.0);
    float sinAir2=eta*eta*(1.0-cosWater*cosWater);
    vec2 distorted=clamp(uv+n.xz*u.absorption.w*2.0,vec2(0.001),vec2(0.999));
    vec3 above=texture(sceneImage,distorted).rgb;
    float window=1.0-smoothstep(0.82,1.0,sinAir2);
    float fresnel=sinAir2<1.0 ? 0.02+0.98*pow(1.0-sqrt(1.0-sinAir2),5.0) : 1.0;
    // Total internal reflection shimmers with the slope of the waves.
    vec3 mirrored=u.color.rgb*(0.85+2.5*length(n.xz));
    vec3 col=mix(mirrored,above,window*(1.0-fresnel));
    vec3 transmission=exp(-u.absorption.rgb*0.35*length(u.eye.xyz-world));
    return vec4(mix(u.color.rgb,col,transmission),1);
}
void main() {
    vec3 n=normalize(normal), v=normalize(u.eye.xyz-world);
    vec4 clip=u.vp*vec4(world,1), reflected=u.reflectionVP*vec4(world,1);
    vec2 uv=clip.xy/clip.w*0.5+0.5;
    if(u.eye.y<u.model[3].y+u.domain.z) { outColor=underside(n,v,uv); return; }
    vec2 distorted=clamp(uv+n.xz*u.absorption.w,vec2(0.001),vec2(0.999));
    float depth=texture(sceneDepth,distorted).r;
    vec4 bottom=u.inverseVP*vec4(distorted*2-1,depth,1);
    bottom/=bottom.w;
    float thickness=max(world.y-bottom.y,0);
    vec3 transmission=exp(-u.absorption.rgb*thickness);
    vec3 refracted=mix(u.color.rgb,texture(sceneImage,distorted).rgb,transmission);
    vec2 ruv=clamp(reflected.xy/reflected.w*0.5+0.5+n.xz*u.absorption.w,vec2(0.001),vec2(0.999));
    vec3 reflection=texture(reflectionImage,ruv).rgb;
    float fresnel=0.02+0.98*pow(1-max(dot(n,v),0),5);
    vec3 base=u.flags.y>0.5?refracted:u.color.rgb;
    if(u.flags.x>0.5) base=mix(base,reflection,fresnel);
    vec3 l=normalize(vec3(-0.4,1,0.3));
    float spec=pow(max(dot(n,normalize(l+v)),0),96);
    outColor=vec4(base*(0.8+0.2*max(dot(n,l),0))+vec3(spec*0.6),1);
}
