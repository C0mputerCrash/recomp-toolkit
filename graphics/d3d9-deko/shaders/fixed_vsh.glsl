#version 460

vec4 readAttribute(int index) {
    vec4 value=attributeD9(index);
    if((uint(params[7].w)&(1u<<uint(index)))!=0u) value.w=1.0;
    return value;
}

#ifdef D9_BLEND
struct BlendMatrix {
    vec4 camera[4];
    vec4 clip[4];
    vec4 normal[3];
};
layout(std430, binding=1) readonly buffer BlendPalette { BlendMatrix matrices[]; };
#endif

vec4 matrix4(vec4 p, int base) {
    return p.x*fc[base]+p.y*fc[base+1]+p.z*fc[base+2]+p.w*fc[base+3];
}
vec3 safeNormal(vec3 p) {
    float d=length(p);
    return d>0.0?p/d:vec3(0.0);
}
vec4 material(int source, vec4 fallback) {
    if(ic[2].x!=0) {
        if(source==1 && ic[2].z!=0) return readAttribute(1);
        if(source==2 && ic[2].w!=0) return readAttribute(2);
    }
    return fallback;
}

void main() {
    vec4 p=readAttribute(0), camera=vec4(0.0), pos;
    vec3 normal=vec3(0.0);
    if(params[5].x==1.0) {
        vec2 xy=(p.xy-params[6].xy+vec2(0.5))*2.0/params[6].zw;
        float w=p.w!=0.0?1.0/p.w:1.0;
        pos=vec4((xy.x-1.0)*w,(1.0-xy.y)*w,p.z*w,w);
        varyings[0]=ic[2].z!=0?readAttribute(1):vec4(1.0);
        varyings[1]=ic[2].w!=0?readAttribute(2):vec4(0.0);
    } else {
        vec3 n=readAttribute(11).xyz;
#ifdef D9_BLEND
        int mode=ic[11].x;
        if(mode==5) {
            if(ic[11].z!=0) p=mix(p,readAttribute(14),params[7].x);
            if(ic[11].w!=0) n=mix(n,readAttribute(15).xyz,params[7].x);
        }
        if(mode>=1 && mode<=4) {
            int explicitWeights=mode==4?0:mode, count=explicitWeights+1;
            vec4 weights=vec4(0.0), indices=readAttribute(13);
            if(ic[11].y==2) indices=round(indices.zyxw*255.0);
            float remaining=1.0;
            for(int i=0;i<explicitWeights;++i) {
                weights[i]=readAttribute(12)[i]; remaining-=weights[i];
            }
            weights[explicitWeights]=remaining;
            camera=vec4(0.0); pos=vec4(0.0);
            for(int i=0;i<count;++i) {
                int index=ic[11].y!=0?clamp(int(indices[i]),0,255):i;
                BlendMatrix m=matrices[index];
                camera+=weights[i]*(p.x*m.camera[0]+p.y*m.camera[1]+p.z*m.camera[2]+p.w*m.camera[3]);
                pos+=weights[i]*(p.x*m.clip[0]+p.y*m.clip[1]+p.z*m.clip[2]+p.w*m.clip[3]);
                normal+=weights[i]*(n.x*m.normal[0].xyz+n.y*m.normal[1].xyz+n.z*m.normal[2].xyz);
            }
        } else
#endif
        {
            camera=matrix4(p,0);
            pos=matrix4(p,4);
            if(ic[2].y!=0) normal=n.x*fc[8].xyz+n.y*fc[9].xyz+n.z*fc[10].xyz;
        }
        if(ic[2].y!=0 && ic[0].y!=0) normal=safeNormal(normal);
        if(ic[0].x==0) {
            varyings[0]=ic[2].z!=0?readAttribute(1):fc[11];
            varyings[1]=ic[2].w!=0?readAttribute(2):vec4(0.0);
        } else {
            vec4 diffuse=material(ic[1].x,fc[11]);
            vec4 ambient=material(ic[1].y,fc[12]);
            vec4 specular=material(ic[1].z,fc[13]);
            vec4 emissive=material(ic[1].w,fc[14]);
            vec3 d=emissive.rgb+ambient.rgb*fc[15].rgb, s=vec3(0.0);
            vec3 eye=ic[0].w!=0?safeNormal(-camera.xyz):vec3(0.0,0.0,-1.0);
            for(int i=0;i<int(params[5].w);++i) {
                int base=17+7*i;
                vec4 lp=fc[base], ld=fc[base+1], att=fc[base+5], spot=fc[base+6];
                vec3 l;
                float scale=1.0;
                if(lp.w==3.0) l=-safeNormal(ld.xyz);
                else {
                    vec3 delta=lp.xyz-camera.xyz;
                    float distance=length(delta);
                    if(distance>ld.w || distance==0.0) continue;
                    float denom=att.x+att.y*distance+att.z*distance*distance;
                    if(denom<=0.0) continue;
                    l=delta/distance; scale=1.0/denom;
                    if(lp.w==2.0) {
                        float rho=dot(-l,safeNormal(ld.xyz));
                        float factor=rho>spot.x?1.0:rho<=spot.y?0.0:
                          pow(clamp((rho-spot.y)/max(spot.x-spot.y,1e-20),0.0,1.0),att.w);
                        scale*=factor;
                    }
                }
                float lambert=max(dot(normal,l),0.0);
                d+=scale*(ambient.rgb*fc[base+4].rgb+diffuse.rgb*fc[base+2].rgb*lambert);
                if(ic[0].z!=0) {
                    float factor=pow(max(dot(normal,safeNormal(l+eye)),0.0),fc[16].x);
                    s+=scale*specular.rgb*fc[base+3].rgb*factor;
                }
            }
            varyings[0]=clamp(vec4(d,diffuse.a),0.0,1.0);
            varyings[1]=clamp(vec4(s,ic[0].z!=0?specular.a:0.0),0.0,1.0);
        }
    }
    for(int stage=0;stage<8;++stage) {
        ivec4 cfg=ic[3+stage];
        vec4 uv=readAttribute(3+cfg.x);
        if(params[5].x!=1.0) {
            if(cfg.y==1) uv=vec4(normal,1.0);
            else if(cfg.y==2) uv=camera;
            else if(cfg.y==3 || cfg.y==4) {
                vec3 r=reflect(safeNormal(camera.xyz),safeNormal(normal));
                if(cfg.y==3) uv=vec4(r,1.0);
                else {
                    float m=2.0*length(vec3(r.xy,r.z+1.0));
                    uv=vec4(m>0.0?r.x/m+0.5:0.5,m>0.0?-r.y/m+0.5:0.5,0.0,1.0);
                }
            }
            if((cfg.z&7)!=0) {
                if(cfg.y==0 && cfg.w<4) {
                    uv[cfg.w]=1.0;
                    for(int j=cfg.w+1;j<4;++j) uv[j]=0.0;
                }
                uv=matrix4(uv,80+4*stage);
            }
        }
        setVaryingD9(stage+2,uv);
    }
    float fog=1.0;
    if(params[2].w>0.5 && params[3].x!=0.0) {
        float z=params[4].x>0.5?length(camera.xyz):abs(camera.z);
        if(params[5].x==1.0 && ic[2].w!=0) fog=readAttribute(2).a;
        else if(params[3].x==1.0) fog=exp(-params[3].w*z);
        else if(params[3].x==2.0) {float d=params[3].w*z; fog=exp(-d*d);}
        else if(params[3].x==3.0)
            fog=params[3].z!=params[3].y?(params[3].z-z)/(params[3].z-params[3].y):0.0;
    }
    varyings[10]=vec4(clamp(fog,0.0,1.0));
    varyings[11]=vec4(params[5].x==1.0?p.z:pos.z);
    gl_Position=pos;
    // Modes 1/2 use POINTSIZE, modes 3/4 use the vertex declaration.
    int pointMode=int(params[4].y);
    float pointSize=pointMode>=3?readAttribute(ic[12].x).x:params[0].w;
    if(pointMode==2 || pointMode==4) {
        float distanceFromEye=length(camera.xyz);
        float attenuation=dot(params[1].xyz,vec3(1.0,distanceFromEye,distanceFromEye*distanceFromEye));
        pointSize=attenuation>0.0?params[1].w*pointSize*inversesqrt(attenuation):params[4].w;
    }
    gl_PointSize=clamp(pointSize,params[4].z,params[4].w);
    if(params[5].x!=1.0) gl_Position.xy+=params[0].xy*gl_Position.w;
}
