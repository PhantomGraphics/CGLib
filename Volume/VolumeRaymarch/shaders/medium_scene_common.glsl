struct Medium {mat4 inverse;uvec4 dimensions;vec4 optical;};
struct Light {vec4 positionKind;vec4 directionRange;vec4 colorIntensity;vec4 cone;};
struct Triangle {vec4 a;vec4 b;vec4 c;};
struct Ray {vec4 originDistance;vec4 direction;};
struct Result {vec4 radianceTransmittance;vec4 status;};
layout(std430,binding=0) readonly buffer Density {float density[];};
layout(std430,binding=1) readonly buffer Media {Medium media[];};
layout(std430,binding=2) readonly buffer Lights {Light lights[];};
layout(std430,binding=3) readonly buffer Triangles {Triangle opaque[];};
#ifdef MEDIUM_FRAGMENT
layout(std140,binding=4) uniform Settings {uvec4 counts;vec3 march;uint maxSteps;mat4 inverseViewProjection;vec4 eye;} settings;
#else
layout(push_constant) uniform Settings {uvec4 counts;vec3 march;uint maxSteps;} settings;
#endif
float phase(float c,float g){float d=1+g*g-2*g*c;d=max(d,1e-6);return (1-g*g)/(12.566370614359172*d*sqrt(d));}
float value(Medium m,ivec3 p){ivec3 n=ivec3(m.dimensions.xyz);return density[uint(m.dimensions.w)+uint((p.z*n.y+p.y)*n.x+p.x)];}
float sigma(Medium m,vec3 world){
    vec3 p=(m.inverse*vec4(world,1)).xyz,n=vec3(m.dimensions.xyz);
    if(any(lessThan(p,vec3(0)))||any(greaterThan(p,n)))return 0;
    p=clamp(p-.5,vec3(0),n-1);ivec3 b=ivec3(floor(p));vec3 a=fract(p);float rho=0;
    for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x)
        rho+=value(m,min(b+ivec3(x,y,z),ivec3(n)-1))*(x==1?a.x:1-a.x)*(y==1?a.y:1-a.y)*(z==1?a.z:1-a.z);
    return rho*m.optical.x*m.optical.y;
}
bool box(vec3 o,vec3 d,vec3 hi,out float a,out float b){
    a=0;b=1e30;
    for(int i=0;i<3;++i){if(abs(d[i])<1e-12){if(o[i]<0||o[i]>hi[i])return false;}
        else{float p=-o[i]/d[i],q=(hi[i]-o[i])/d[i];a=max(a,min(p,q));b=min(b,max(p,q));if(a>b)return false;}}
    return b>=0;
}
bool interval(vec3 o,vec3 d,float distance,out float start,out float end){
    start=distance;end=0;
    for(uint i=0;i<settings.counts.x;++i){float a,b;Medium m=media[i];
        if(box((m.inverse*vec4(o,1)).xyz,(m.inverse*vec4(d,0)).xyz,vec3(m.dimensions.xyz),a,b)){start=min(start,a);end=max(end,min(b,distance));}}
    return start<end;
}
bool triangleHit(uint i,vec3 o,vec3 d,float distance){
    Triangle tri=opaque[i];vec3 e1=tri.b.xyz-tri.a.xyz,e2=tri.c.xyz-tri.a.xyz,p=cross(d,e2);
    float det=dot(e1,p);if(abs(det)<1e-8)return false;vec3 t=o-tri.a.xyz;float u=dot(t,p)/det;if(u<0||u>1)return false;
    vec3 q=cross(t,e1);float v=dot(d,q)/det;if(v<0||u+v>1)return false;float hit=dot(e2,q)/det;return hit>1e-4&&hit<distance-1e-4;
}
#ifdef MEDIUM_FRAGMENT
struct ShadowNode{vec4 lower;vec4 upper;uvec4 children;};
layout(std430,binding=7) readonly buffer ShadowNodes{ShadowNode shadowNodes[];};
#endif
bool blocked(vec3 o,vec3 d,float distance){
#ifdef MEDIUM_FRAGMENT
    if(settings.counts.z==0)return false;
    uint stack[64];int top=0;stack[top++]=0;
    while(top>0){ShadowNode n=shadowNodes[stack[--top]];float a,b;
        if(!box(o-n.lower.xyz,d,n.upper.xyz-n.lower.xyz,a,b)||a>=distance)continue;
        if(n.children.w>0){for(uint i=0;i<n.children.w;++i)if(triangleHit(n.children.z+i,o,d,distance))return true;}
        else{stack[top++]=n.children.x;stack[top++]=n.children.y;}
    }
#else
    for(uint i=0;i<settings.counts.z;++i)if(triangleHit(i,o,d,distance))return true;
#endif
    return false;
}
float transmittance(vec3 o,vec3 d,float distance,inout bool cap,bool opaqueShadow){
    if(opaqueShadow&&blocked(o,d,distance))return 0;float start,end;if(!interval(o,d,distance,start,end))return 1;
    float tau=0,t=start;
    for(uint i=0;i<settings.maxSteps&&t<end;++i){float ds=min(settings.march.y,end-t);if(t+ds<=t){cap=true;return 1;}
        vec3 x=o+d*(t+.5*ds);float s=0;for(uint m=0;m<settings.counts.x;++m)s+=sigma(media[m],x);tau+=s*ds;t+=ds;}
    if(t<end)cap=true;return exp(-tau);
}

Result integrateRay(Ray ray){
vec3 o=ray.originDistance.xyz,d=ray.direction.xyz;float start,end;
    Result result;result.radianceTransmittance=vec4(0,0,0,1);result.status=vec4(0);
    if(!interval(o,d,ray.originDistance.w,start,end)){return result;}
    vec3 radiance=vec3(0);float T=1,t=start;bool cap=false;uint steps=0;
    for(;steps<settings.maxSteps&&t<end;++steps){float ds=min(settings.march.x,end-t);if(t+ds<=t){cap=true;break;}
        vec3 x=o+d*(t+.5*ds),source=vec3(0);float total=0;
        for(uint m=0;m<settings.counts.x;++m){float s=sigma(media[m],x);total+=s;source+=vec3(s*media[m].optical.z*settings.march.z);}
        if(total>0)for(uint l=0;l<settings.counts.y;++l){Light light=lights[l];vec3 toLight;float distance=1e30,attenuation=1;
            if(light.positionKind.w==0)toLight=-normalize(light.directionRange.xyz);
            else{toLight=light.positionKind.xyz-x;distance=length(toLight);if(distance<1e-5)continue;toLight/=distance;attenuation=1/(distance*distance);
                if(light.directionRange.w>0){float f=distance/light.directionRange.w;float cutoff=max(0,1-f*f*f*f);attenuation*=cutoff*cutoff;}
                if(light.positionKind.w==2){float c=dot(-toLight,normalize(light.directionRange.xyz)),width=light.cone.x-light.cone.y;
                    attenuation*=width>0?clamp((c-light.cone.y)/width,0,1):(c>=light.cone.x?1:0);}}
            if(attenuation<=0)continue;
            vec3 Li=light.colorIntensity.xyz*(light.colorIntensity.w*attenuation*transmittance(x,toLight,distance,cap,light.cone.z==0));
            for(uint m=0;m<settings.counts.x;++m)source+=Li*(sigma(media[m],x)*media[m].optical.z*phase(dot(toLight,d),media[m].optical.w));
        }
        if(total>0){float a=1-exp(-total*ds);radiance+=T*a*source/total;T*=1-a;}t+=ds;
    }
    result.radianceTransmittance=vec4(radiance,T);result.status=vec4(float(steps),(cap||t<end)?1:0,0,0);return result;
}
