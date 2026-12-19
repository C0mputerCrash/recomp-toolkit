#version 460
// Deko uses zero-to-one clip depth. params[0].xy is the D3D9 half-pixel correction.
layout(location=0) in vec4 attributes[16];
layout(location=0) out vec4 varyings[12];

vec4 readAttribute(int index) {
    vec4 value=attributes[index];
    if((uint(params[7].w)&(1u<<uint(index)))!=0u) value.w=1.0;
    return value;
}

vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {
    uint n=slot&15u, flags=uniformComponent(sampleFlags[n>>2u],n&3u), kind=flags&3u;
    if((flags&4u)!=0u) return vec4(0.0,0.0,0.0,1.0);
    uvec2 handle=uvec2(uniformComponent(handles[n>>2u],n&3u),0u);
    if(projected) coord.xyz/=coord.w;
    vec4 color;
    if(kind==1u) color=textureLod(samplerCube(handle),coord.xyz,coord.w);
    else if(kind==2u) color=textureLod(sampler3D(handle),coord.xyz,coord.w);
    else if(kind==3u) color=vec4(vec3(textureLod(sampler2DShadow(handle),
                                             vec3(coord.xy,clamp(coord.z,0.0,1.0)),coord.w)),1.0);
    else color=textureLod(sampler2D(handle),coord.xy,coord.w);
    return (flags&8u)!=0u?vec4(0.0,0.0,0.0,color.a):color;
}

void main() {
    for(int i=0;i<16;++i) v[i]=readAttribute(i);
    executeD9(uint(params[0].z),false);
    gl_Position=outputs[0];
    gl_Position.xy+=params[0].xy*gl_Position.w;
    for(int i=0;i<11;++i) varyings[i]=outputs[i+1];
    varyings[11]=vec4(gl_Position.z);
}
