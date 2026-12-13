#version 430 core
layout(location = 1) uniform vec2 d9_viewport_size;
struct VSP {
    vec4 halfpix;
    vec4 ascale[16];
};
struct PSP {
    float alpha_ref;
    int alpha_func;
    int fog_mode;
    int pad0_;
    vec4 fog_color;
    float fog_start;
    float fog_end;
    float fog_density;
    float pad1_;
    vec4 lod_bias[4];
};
struct V2F {
    vec4 pos;
    vec4 d0_;
    vec4 d1_;
    vec4 t0_;
    vec4 t1_;
    vec4 t2_;
    vec4 t3_;
    vec4 t4_;
    vec4 t5_;
    vec4 t6_;
    vec4 t7_;
    float fog;
    float fogz;
};
struct VIn {
    vec4 v0_;
};
layout(std140, binding = 1) uniform VSP_block_0Vertex { VSP _group_0_binding_1_vs; };

layout(location = 0) in vec4 _p2vs_location0;
layout(location = 0) smooth out vec4 _vs2fs_location0;
layout(location = 1) smooth out vec4 _vs2fs_location1;
layout(location = 2) smooth out vec4 _vs2fs_location2;
layout(location = 3) smooth out vec4 _vs2fs_location3;
layout(location = 4) smooth out vec4 _vs2fs_location4;
layout(location = 5) smooth out vec4 _vs2fs_location5;
layout(location = 6) smooth out vec4 _vs2fs_location6;
layout(location = 7) smooth out vec4 _vs2fs_location7;
layout(location = 8) smooth out vec4 _vs2fs_location8;
layout(location = 9) smooth out vec4 _vs2fs_location9;
layout(location = 10) smooth out float _vs2fs_location10;
layout(location = 11) smooth out float _vs2fs_location11;

vec4 d9_dz(vec4 v) {
    return vec4((v.x / v.z), (v.y / v.z), v.z, v.w);
}

vec4 d9_dw(vec4 v_1) {
    return vec4((v_1.x / v_1.w), (v_1.y / v_1.w), v_1.z, v_1.w);
}

vec4 d9_lit(vec4 a) {
    vec4 o_1 = vec4(0.0);
    bool local = false;
    o_1 = vec4(1.0, max(a.x, 0.0), 0.0, 1.0);
    if ((a.x > 0.0)) {
        local = (a.y > 0.0);
    } else {
        local = false;
    }
    bool _e18 = local;
    if (_e18) {
        o_1.z = pow(a.y, clamp(a.w, -127.9961, 127.9961));
    }
    vec4 _e26 = o_1;
    return _e26;
}

vec4 d9_round(vec4 v_2) {
    return (sign(v_2) * floor((abs(v_2) + vec4(0.5))));
}

vec4 d9_alpha(vec4 v_3) {
    return vec4(0.0, 0.0, 0.0, v_3.x);
}

vec4 d9_shadow(sampler2DShadow t, vec4 c) {
    float r_1 = textureLod(t, vec3(c.xy, clamp(c.z, 0.0, 1.0)), 0.0);
    return vec4(r_1, r_1, r_1, 1.0);
}

vec4 d9_nrm(vec4 a_1) {
    float l = length(a_1.xyz);
    if ((l > 0.0)) {
        return (a_1 / vec4(l));
    }
    return vec4(0.0);
}

void main() {
    VIn vin = VIn(_p2vs_location0);
    vec4 r[32] = vec4[32](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec4 a0_ = vec4(0.0);
    vec4 opos = vec4(0.0);
    vec4 ofog = vec4(1.0);
    vec4 opsize = vec4(1.0);
    vec4 od[2] = vec4[2](vec4(0.0), vec4(0.0));
    vec4 ov[12] = vec4[12](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec4 vv[16] = vec4[16](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    V2F o = V2F(vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), 0.0, 0.0);
    vec4 _e21 = _group_0_binding_1_vs.ascale[0];
    vv[0] = (vin.v0_ * _e21);
    vec4 _e25 = vv[0];
    ov[0] = _e25.xyzw;
    vec4 _e29 = ov[0];
    vec4 _e33 = _group_0_binding_1_vs.halfpix;
    float _e37 = ov[0].w;
    vec4 _e41 = ov[0];
    vec4 d9_pos = vec4((_e29.xy + (_e33.xy * _e37)), _e41.zw);
    o.pos = d9_pos;
    o.fogz = d9_pos.z;
    V2F _e47 = o;
    gl_Position = _e47.pos;
    _vs2fs_location0 = _e47.d0_;
    _vs2fs_location1 = _e47.d1_;
    _vs2fs_location2 = _e47.t0_;
    _vs2fs_location3 = _e47.t1_;
    _vs2fs_location4 = _e47.t2_;
    _vs2fs_location5 = _e47.t3_;
    _vs2fs_location6 = _e47.t4_;
    _vs2fs_location7 = _e47.t5_;
    _vs2fs_location8 = _e47.t6_;
    _vs2fs_location9 = _e47.t7_;
    _vs2fs_location10 = _e47.fog;
    _vs2fs_location11 = _e47.fogz;
    gl_Position.yz = vec2(-gl_Position.y, gl_Position.z * 2.0 - gl_Position.w);
    gl_Position.xy += vec2(-1.0 / d9_viewport_size.x, 1.0 / d9_viewport_size.y) * gl_Position.w;
    return;
}
