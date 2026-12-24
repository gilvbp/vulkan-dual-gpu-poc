#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(push_constant) uniform Frame { uint id, width, height; } frame;

// Seven-segment digits, with bit 0 at the top and bit 6 in the middle.
const uint mask[10] = uint[10](63,6,91,79,102,109,125,7,127,111);
bool digit(uint n, ivec2 p) {
    if (p.x >= 7 || p.y >= 11) return false;
    uint bit = p.y==0 ? 1 : p.y==5 ? 64 : p.y==10 ? 8 :
               p.x==0 ? (p.y<5?32:16) : p.x==6 ? (p.y<5?2:4) : 0;
    return (mask[n] & bit)!=0;
}
void main(){
    uvec2 xy=uvec2(gl_FragCoord.xy);
    float t=float(frame.id%4096u);
    vec3 c=vec3(uv,0.5+0.5*cos(6.283185*(uv.x-uv.y)+t*0.025));
    if(uv.y>0.76) c=vec3(float((xy.x^xy.y^frame.id)&1u));
    if((xy.x+frame.width-(frame.id*7u)%frame.width)%frame.width<max(frame.width/65u,1u)) c=vec3(1,0.22,0.04);
    if((xy.y+frame.height-(frame.id*3u)%frame.height)%frame.height<3u)c=vec3(0,1,1);
    ivec2 p=ivec2(xy/max(1u,min(frame.width/160u,frame.height/90u)))-ivec2(3);
    if(p.x>=0 && p.x<63 && p.y>=0 && p.y<11){
        uint id=frame.id;
        for(int i=p.x/9;i<6;++i)id/=10u;
        c=vec3(digit(id%10u,ivec2(p.x%9,p.y))?1.0:0.02);
    }
    // Exact black/white bits survive all tested formats and channel orders.
    if(xy.y==0 && xy.x<24) c=vec3(float((frame.id>>xy.x)&1u));
    color=vec4(c,1.0);
}
