#version 450
layout(location=0) out vec4 outColor;
layout(set=0,binding=0) uniform Params {
    vec4 radiusStrength;
    vec4 projection;
    vec4 edges; // depth tolerance, normal cosine, support cap, pass (0=X,1=Y)
} p;
layout(set=0,binding=1) uniform sampler2D sourceImage;
layout(set=0,binding=2) uniform sampler2D diffuseImage;
layout(set=0,binding=3) uniform sampler2D specularImage;
layout(set=0,binding=4) uniform sampler2D normalImage;
layout(set=0,binding=5) uniform sampler2D metadataImage;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy), extent = textureSize(sourceImage,0);
    vec4 original = texelFetch(diffuseImage,pixel,0);
    vec3 filtered = texelFetch(sourceImage,pixel,0).rgb;
    vec3 center = texelFetch(metadataImage,pixel,0).rgb; // depth,mask,region
    bool horizontal = p.edges.w < 0.5;
    if (p.radiusStrength.w > 0.0 && center.x > 0.0 && center.y > 0.0 && center.z > 0.0) {
        // Log scale avoids overflow/0*infinity for extreme but finite parameters.
        float logScale = log(0.5)+log(horizontal ? float(extent.x) : float(extent.y))
            +log(horizontal ? p.projection.x : p.projection.y);
        if (p.projection.z < 0.5) logScale -= log(center.x);
        vec3 sigma;
        for (int c = 0; c < 3; ++c)
            sigma[c] = p.radiusStrength[c] == 0.0 ? 0.0 : exp(min(log(p.edges.z),log(p.radiusStrength[c])+logScale));
        int support = min(int(p.edges.z),int(ceil(3.0*max(sigma.x,max(sigma.y,sigma.z)))));
        vec3 normal = normalize(texelFetch(normalImage,pixel,0).xyz);
        vec3 total = vec3(0.0), weightSum = vec3(0.0);
        for (int i = -support; i <= support; ++i) {
            ivec2 at = pixel+(horizontal ? ivec2(i,0) : ivec2(0,i));
            if (any(lessThan(at,ivec2(0))) || any(greaterThanEqual(at,extent))) continue;
            vec3 metadata = texelFetch(metadataImage,at,0).rgb;
            if (metadata.z != center.z || metadata.y <= 0.0 || metadata.x <= 0.0 ||
                abs(metadata.x-center.x) > p.edges.x || dot(normal,normalize(texelFetch(normalImage,at,0).xyz)) < p.edges.y) continue;
            vec3 weights;
            for (int c = 0; c < 3; ++c)
                weights[c] = sigma[c] < 1e-6 ? (i == 0 ? 1.0 : 0.0) : exp(-0.5*float(i*i)/(sigma[c]*sigma[c]));
            weights *= metadata.y;
            total += texelFetch(sourceImage,at,0).rgb*weights; weightSum += weights;
        }
        for (int c = 0; c < 3; ++c) if (weightSum[c] > 0.0) filtered[c] = total[c]/weightSum[c];
    }
    vec3 color = horizontal ? filtered : mix(original.rgb,filtered,center.z > 0.0 ? p.radiusStrength.w*center.y : 0.0)
        + texelFetch(specularImage,pixel,0).rgb;
    outColor = vec4(color,original.a);
}
