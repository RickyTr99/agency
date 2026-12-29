#include "gpu/xenos/vulkan/native_shaders.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <stdexcept>

namespace rex::gpu::vulkan {
namespace {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;
using Bytes = std::span<const u8>;
using Use = std::pair<u32, u32>;  // semantic and its index

constexpr char kHead[] = R"GLSL(#version 450
layout(set=0,binding=0,std140) uniform V{vec4 VC[256];};
layout(set=0,binding=1,std140) uniform P{vec4 PC[256];};
layout(set=0,binding=2,std140) uniform Comuni{vec4 schermo;uvec4 bit[2];uvec4 cicli[8];float alfa,scala,scalat;uint scalate;uvec4 resto;vec4 zeta;uvec4 tex[4];vec4 piano[6];};
#define BIT(n) ((bit[(n)>>7][((n)>>5)&3]>>((n)&31)&1u)!=0u)
#define CICLO(n) cicli[(n)>>2][(n)&3]
float finito(float x){return clamp(x,-3.4028235e38,3.4028235e38);}
vec4 cubo(vec4 a){float x=a.z,y=a.w,z=a.x;vec3 m=abs(vec3(x,y,z));
if(m.z>=m.x&&m.z>=m.y)return vec4(-y,z<0.?-x:x,2.*z,z<0.?5.:4.);if(m.y>=m.x)return vec4(y<0.?-z:z,x,2.*y,y<0.?3.:2.);return vec4(-y,x<0.?z:-z,2.*x,x<0.?1.:0.);}
vec3 direzione(vec3 c){float s=c.x*2.-3.,t=c.y*2.-3.;int f=int(c.z+.5);return f==0?vec3(1,-t,-s):f==1?vec3(-1,-t,s):f==2?vec3(s,1,t):f==3?vec3(s,-1,-t):f==4?vec3(s,-t,1):vec3(-s,-t,-1);}
)GLSL";

constexpr char kAdjust[] = R"GLSL(layout(constant_id=63) const uint CORREGGI=0u;
// tex: 16 bits for each fetch constant, signs of the components (2 = from 0..1 to -1..1) and a 6 bit exponent
vec4 agg(uint n,vec4 f){if(CORREGGI==0u)return f;uint w=tex[n>>3][n>>1&3u]>>((n&1u)*16u);for(int k=0;k<4;k++)if((w>>uint(2*k)&3u)==2u)f[k]=f[k]*2.-1.;return f*exp2(float(bitfieldExtract(int(w),8,6)));}
)GLSL";

constexpr char kRead[] = R"GLSL(layout(set=2,binding=0,std430) readonly buffer F{uint d[];}flussi[4];
int bs(uint w,int o,int n){return bitfieldExtract(int(w),o,n);}
float nc(uint w,int o,int n,uint D){bool s=(D&64u)!=0u,i=(D&128u)!=0u;float v=s?float(bs(w,o,n)):float(bitfieldExtract(w,o,n));return i?v:s?max(v/float((1<<(n-1))-1),-1.):v/float((1u<<n)-1u);}
// No resto[b] or flussi[b]: indexed with a specialization constant they read wrong data from time to time on the Adreno 830 (probably its driver); an explicit choice does not
#define SCEGLI(x,y,z,w) (b==0u?x:b==1u?y:b==2u?z:w)
// D: format 0-5, signed 6, integer 7, stride 8-15, offset 16-23 (words), stream 24-25
vec4 leggi(uint D,float ix){uint f=D&63u,b=D>>24&3u;int q=int(floor(ix))*int(D>>8&255u)+int(D>>16&255u)+int(SCEGLI(resto.x,resto.y,resto.z,resto.w));
#define W(k) SCEGLI(flussi[0].d[q+k],flussi[1].d[q+k],flussi[2].d[q+k],flussi[3].d[q+k])
vec4 r=vec4(0,0,0,1);uint w=W(0);
if(f==57u)return vec4(uintBitsToFloat(uvec3(w,W(1),W(2))),1);if(f==38u)return uintBitsToFloat(uvec4(w,W(1),W(2),W(3)));
if(f==37u)return vec4(uintBitsToFloat(uvec2(w,W(1))),0,1);if(f==36u)return vec4(uintBitsToFloat(w),0,0,1);
if(f==31u)return vec4(unpackHalf2x16(w),0,1);if(f==32u)return vec4(unpackHalf2x16(w),unpackHalf2x16(W(1)));
if(f==6u)return vec4(nc(w,0,8,D),nc(w,8,8,D),nc(w,16,8,D),nc(w,24,8,D));if(f==7u)return vec4(nc(w,0,10,D),nc(w,10,10,D),nc(w,20,10,D),nc(w,30,2,D));
if(f==16u)return vec4(nc(w,0,11,D),nc(w,11,11,D),nc(w,22,10,D),1);if(f==25u)return vec4(nc(w,0,16,D),nc(w,16,16,D),0,1);
if(f==26u){uint z=W(1);return vec4(nc(w,0,16,D),nc(w,16,16,D),nc(z,0,16,D),nc(z,16,16,D));}return r;}
)GLSL";

constexpr char kSwizzle[] = R"GLSL(// S: 12 bits of swizzle (0-3 = xyzw, 4 = 0, 5 = 1, 7 = do not write), then 4 bits of mode: 1 = 8 bit integer, 2/3 = 10_11_11 unsigned/signed read as unorm8, 4/5 = 16 bit integer, 6/7 = 2_10_10_10 integer unsigned/signed
float pezzo(uint w,int o,int n,bool s){return s?max(float(bitfieldExtract(int(w),o,n))/float((1<<(n-1))-1),-1.):float(bitfieldExtract(w,o,n))/float((1<<n)-1);}
vec4 scambia(vec4 f,uint S,vec4 r){uint m=S>>12;if(m==1u)f=floor(f*255.+.5);if(m>=4u)f=floor(f*(m==4u?vec4(65535):m==5u?vec4(32767):m==6u?vec4(1023,1023,1023,3):vec4(511,511,511,1))+.5);else if(m>=2u){uvec4 b=uvec4(f*255.+.5);uint w=b.x|b.y<<8|b.z<<16|b.w<<24;f=vec4(pezzo(w,0,11,m==3u),pezzo(w,11,11,m==3u),pezzo(w,22,10,m==3u),1);}
for(int k=0;k<4;k++){uint q=(S>>uint(3*k))&7u;if(q<4u)r[k]=f[q];else if(q<6u)r[k]=float(q-4u);}return r;}
)GLSL";

constexpr char kAlphaTest[] = R"GLSL(if(FALFA!=7){float x=oC0.w;if(!(FALFA==1&&x<alfa||FALFA==2&&x==alfa||FALFA==3&&x<=alfa||FALFA==4&&x>alfa||FALFA==5&&x!=alfa||FALFA==6&&x>=alfa))SCARTA;})GLSL";

constexpr char kMacros[] = R"GLSL(#define TEX(T,u) texture(T,u)
#define TEXB(T,u,b) texture(T,u,b)
#define LOD(T,u,l) textureLod(T,u,l)
#define PUNTO(T,u,l) texelFetch(T,u,l)
#define DIM(n,T) (vec2(textureSize(T,0))/((scalate>>n&1u)!=0u?scalat:1.))
#define SCARTA discard
#define PILA(A,B,u) (u.z<.5?textureLod(A,u.xy,0.):textureLod(B,u.xy,0.))
)GLSL";

constexpr const char* kVector[] = {
    "A+B",
    "A*B",
    "max(A,B)",
    "min(A,B)",
    "vec4(equal(A,B))",
    "vec4(greaterThan(A,B))",
    "vec4(greaterThanEqual(A,B))",
    "vec4(notEqual(A,B))",
    "fract(A)",
    "trunc(A)",
    "floor(A)",
    "A*B+C",
    "mix(C,B,equal(A,vec4(0)))",
    "mix(C,B,greaterThanEqual(A,vec4(0)))",
    "mix(C,B,greaterThan(A,vec4(0)))",
    "vec4(dot(A,B))",
    "vec4(dot(A.xyz,B.xyz))",
    "vec4(dot(A.xy,B.xy)+C.x)",
    "cubo(A)"};
constexpr const char* kScalar[] = {
    "a+b",
    "a+ps",
    "a*b",
    "a*ps",
    "",
    "max(a,b)",
    "min(a,b)",
    "float(a==0.)",
    "float(a>0.)",
    "float(a>=0.)",
    "float(a!=0.)",
    "fract(a)",
    "trunc(a)",
    "floor(a)",
    "exp2(a)",
    "",
    "finito(log2(a))",
    "",
    "",
    "finito(1./a)",
    "",
    "",
    "finito(inversesqrt(a))",
    "max(a,b)",
    "max(a,b)",
    "a-b",
    "",
    "float(a!=0.)",
    "float(a==0.)",
    "float(a<=0.)",
    "float(a<0.)",
    "a==1.?0.:(a==0.?1.:a)",
    "a-1.<=0.?0.:a-1.",
    "",
    "",
    "",
    "",
    "",
    "",
    "",
    "sqrt(a)",
    "",
    "a*b",
    "a*b",
    "a+b",
    "a+b",
    "a-b",
    "a-b",
    "sin(a)",
    "cos(a)"};
constexpr const char* kSetPredicate[] = {"a==0.", "a!=0.", "a>0.", "a>=0.", "a==1.", "a-1.<=0."};  // from 27

void Check(bool good, const char* what) {
  if (!good) throw std::runtime_error(what);
}

u32 Word(Bytes data, u64 at) {
  Check(at + 4 <= data.size(), "shader data too short");
  return u32(data[at]) << 24 | u32(data[at + 1]) << 16 | u32(data[at + 2]) << 8 | data[at + 3];
}

std::string Str(int64_t value) { return std::to_string(value); }

/** The shortest text that reads back as the same number, written like Python's repr. */
std::string Number(double value) {
  if (value == 0) return std::signbit(value) ? "-0.0" : "0.0";
  char buffer[40];
  const auto end = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific).ptr;
  std::string text(buffer, end), sign;
  if (text[0] == '-') {
    sign = "-";
    text.erase(0, 1);
  }
  const size_t e = text.find('e');
  const int exponent = std::stoi(text.substr(e + 1));
  std::string digits = text.substr(0, e);
  if (digits.size() > 1) digits.erase(1, 1);
  if (exponent < -4 || exponent >= 16) {
    if (digits.size() > 1) digits.insert(1, ".");
    const std::string power = Str(std::abs(exponent));
    return sign + digits + (exponent < 0 ? "e-" : "e+") + (power.size() < 2 ? "0" : "") + power;
  }
  if (exponent < 0) return sign + "0." + std::string(-exponent - 1, '0') + digits;
  if (int(digits.size()) <= exponent + 1) return sign + digits + std::string(exponent + 1 - digits.size(), '0') + ".0";
  return sign + digits.insert(exponent + 1, ".");
}

int Signed(u32 value, int bits) { return value >> (bits - 1) & 1 ? int(value) - (1 << bits) : int(value); }

u32 ReplaceAll(std::string& text, std::string_view from, std::string_view to) {
  u32 count = 0;
  for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size(), ++count) {
    text.replace(at, from.size(), to);
  }
  return count;
}

struct Container {
  std::vector<u8> data;
  bool pixel;
  std::vector<u32> code;
  u32 definitions;  // offset of the constants written in the shader, 0 for none
};

void FindContainers(Bytes data, std::vector<Container>& out) {
  const u32 n = Word(data, 0), m = Word(data, 4), virtual_size = Word(data, 8), physical_size = Word(data, 12);
  if (16 + u64(virtual_size) + physical_size == data.size()) {
    // A package: entries of hash, metadata and microcode, the last two in separate areas.
    const u64 entries = u64(n) + m;
    std::vector<u64> starts;
    for (u64 i = 16 + 12 * entries; i < 16 + u64(virtual_size); i += 4) {
      const u32 magic = Word(data, i);
      if (magic == 0x102A1100 || magic == 0x102A1101) starts.push_back(i);
    }
    Check(starts.size() == entries, "shader package with unknown entries");
    std::vector<std::pair<u32, u32>> offsets;
    for (u64 k = 0; k < entries; ++k) offsets.emplace_back(Word(data, 20 + 12 * k), Word(data, 24 + 12 * k));
    std::ranges::sort(offsets);
    for (u64 k = 0; k < entries; ++k) {
      const u64 i = starts[k], q = 16 + u64(virtual_size) + offsets[k].second;
      const u64 v = Word(data, i + 4), p = Word(data, i + 8);
      Check(i + v <= data.size() && q + p <= data.size(), "shader package too short");
      std::vector<u8> one(data.begin() + i, data.begin() + i + v);
      one.insert(one.end(), data.begin() + q, data.begin() + q + p);
      one.resize(one.size() + 40);
      FindContainers(one, out);
    }
    return;
  }
  for (u64 i = 0; i + 36 < data.size();) {
    const u64 v = Word(data, i + 4), p = Word(data, i + 8);
    const u32 flags = Word(data, i);
    if ((flags & 0xFFFFFF00) == 0x102A1100 && v + p <= data.size() - i && !Word(data, i + 28) && !Word(data, i + 32)) {
      const u64 shader = i + Word(data, i + 24);
      const u64 start = i + v + Word(data, shader), size = Word(data, shader + 4);
      Container found{{data.begin() + i, data.begin() + i + v + p}, !(flags & 1), {}, Word(data, i + 20)};
      for (u64 k = 0; k + 4 <= size; k += 4) found.code.push_back(Word(data, start + k));
      out.push_back(std::move(found));
      i += v + p;
    } else {
      i += 4;
    }
  }
}

bool IsExec(u64 control) {
  const u64 o = control >> 44;
  return o == 1 || o == 2 || o == 5 || o == 6 || o == 13 || o == 14;
}

/** FNV-1a over the microcode with the vertex fetches cleared: D3D rewrites them when it draws. */
u64 Key(bool pixel, std::vector<u32> w) {
  u32 limit = u32(w.size()) / 3;
  for (u32 i = 0; i < limit; ++i) {
    const u32 a = w[3 * i], m = w[3 * i + 1], z = w[3 * i + 2];
    for (const u64 q : {a | u64(m & 0xFFFF) << 32, m >> 16 | u64(z) << 16}) {
      const u64 o = q >> 44;
      if (!IsExec(q) && o != 3 && o != 4) continue;
      const u32 address = q & 0xFFF;
      if (address) limit = std::min(limit, address);
      for (u32 k = 0; k < (q >> 12 & 7); ++k) {
        const u32 at = 3 * (address + k);
        if ((q >> (16 + 2 * k) & 1) && !(w.at(at) & 31)) w.at(at) = w.at(at + 1) = w.at(at + 2) = 0;
      }
    }
  }
  u64 hash = 0xCBF29CE484222325 ^ u64(pixel);
  for (const u32 x : w) hash = (hash ^ x) * 0x100000001B3;
  return hash;
}

u32 Location(Use use) {
  return (use.first == 5 ? 0 : use.first == 10 ? 16 : use.first == 3 ? 20 : 21 + use.first) + use.second;
}

class Converter {
 public:
  explicit Converter(const Container& c) : pixel_(c.pixel), w_(c.code) {
    const Bytes d = c.data;
    const u64 o = Word(d, 24);
    const u32 inputs = Word(d, o + 20) >> 5 & 31, first = Word(d, o + 24), count = Word(d, o + 28);
    parameter_ = Word(d, o + 12) >> 8 & 255;
    u64 at = o + (pixel_ ? 32 : 36);
    if (!pixel_) {
      Check(u64(first) + count < 4096, "too many vertex elements");
      at += 4 * u64(first);
      for (u32 k = 0; k < count; ++k, at += 4) {
        const u32 e = Word(d, at);
        elements_[e & 0xFFF] = {e >> 12 & 15, e >> 16 & 15};
      }
    }
    for (u32 k = 0; k < inputs; ++k, at += 4) {
      const u32 e = Word(d, at);
      interpolators_.push_back({{e >> 4 & 15, e & 15}, e >> 8 & 15});
    }
    if (!c.definitions) return;
    // Constants written in the shader: float, then integer and boolean.
    const u64 base = Word(d, 4);
    u64 q = u64(c.definitions) + 20;
    for (; Word(d, q); q += 8) {
      const u32 r = Word(d, q) >> 16, n = Word(d, q) & 0xFFFF;
      for (u32 i = 0; i < (n + 3) / 4; ++i) {
        std::array<u32, 4> value;
        for (u32 k = 0; k < 4; ++k) value[k] = Word(d, base + Word(d, q + 4) + 16 * i + 4 * k);
        const u32 constant = r - (pixel_ ? 256 : 0) + i;
        const auto known = std::ranges::find(literals_, constant, &Literal::first);
        if (known == literals_.end()) literals_.emplace_back(constant, value);
        else known->second = value;
      }
    }
    for (q += 4; Word(d, q);) {
      const u32 r = Word(d, q) >> 16, n = Word(d, q) & 0xFFFF;
      q += 4;
      for (u32 i = 0; i < n; ++i, q += 4) integers_[(int(r) - 8992) / 4 + int(i)] = Word(d, q);
    }
  }

  std::string Convert() {
    Body();
    std::string o = kHead;
    for (const auto& [r, v] : literals_) {
      o += "const vec4 c" + Str(int(r)) + "=vec4(";
      for (u32 k = 0; k < 4; ++k) {
        float value;
        std::memcpy(&value, &v[k], 4);
        Check(std::isfinite(value), "constant not finite");
        o += (k ? "," : "") + Number(value);
      }
      o += ");\n";
    }
    const auto specialized = [&](u32 id, char name, size_t k, u32 value) {
      o += "layout(constant_id=" + Str(id + k) + ") const uint " + name + Str(k) + "=" + Str(value) + "u;\n";
    };
    for (size_t k = 0; k < streams_.size(); ++k) specialized(1, 'D', k, 0);
    for (size_t k = 0; k < streams_.size(); ++k) specialized(40, 'Z', k, streams[k].second);
    for (size_t k = 0; k < attributes_.size(); ++k) specialized(16, 'S', k, attributes[k].second);
    if (!attributes_.empty() || !streams_.empty()) o += kSwizzle;
    if (pixel_) o += "layout(constant_id=0) const int FALFA=7;\n";
    std::set<std::string> outputs = written_;
    outputs.erase("oPos");
    outputs.erase("oD");
    o += kMacros;
    if (!textures_.empty()) o += kAdjust;
    // A stacked texture (only the two shadow maps) becomes two images, the second at binding 31.
    std::vector<std::pair<u32, std::string>> images;
    for (const auto& [n, shape] : textures_) images.emplace_back(n, shape == "3D" ? "2D" : shape);
    for (const auto& [n, shape] : textures_) {
      if (shape == "3D") images.emplace_back(31, "2D");
    }
    std::ranges::sort(images);
    for (const auto& [n, shape] : images) {
      o += "layout(set=1,binding=" + Str(n) + ") uniform sampler" + shape + " t" + Str(n) + ";\n";
    }
    if (!streams_.empty()) o += kRead;
    if (!pixel_) {
      for (size_t k = 0; k < attributes_.size(); ++k) o += "layout(location=" + Str(k) + ") in vec4 i" + Str(k) + ";\n";
      for (const std::string& x : outputs) {
        o += "layout(location=" + Str(Location(interpolators_.at(std::stoul(x.substr(1))).first)) + ") out vec4 u" + x + ";\n";
      }
    } else {
      for (const auto& [use, r] : interpolators_) {
        o += "layout(location=" + Str(Location(use)) + ") in vec4 i" + Str(r) + ";\n";
        registers_ = std::max(registers_, r + 1);
      }
      for (const std::string& x : outputs) o += "layout(location=" + x.substr(2) + ") out vec4 u" + x + ";\n";
    }
    const std::string count = Str(std::max(registers_, 1u));
    o += "void main(){\n\tvec4 r[" + count + "];for(int k=0;k<" + count +
         ";k++)r[k]=vec4(0);\n\tint a0=0,aL=0;bool p0=false;float ps=0.,lod=0.;\n";
    for (const std::string& x : written_) o += "\tvec4 " + x + "=vec4(0);\n";
    if (!pixel_) {
      o += "\tr[0].x=float(gl_VertexIndex);\n";
    } else {
      bool taken = false;
      for (const auto& [use, r] : interpolators_) {
        o += "\tr[" + Str(r) + "]=i" + Str(r) + ";\n";
        taken |= r == parameter_;
      }
      if (parameter_ < registers_ && !taken) {
        o += "\tr[" + Str(parameter_) +
             "]=vec4(max(gl_FragCoord.xy/scala-.5,0.)*vec2(gl_FrontFacing?1.:-1.,1.),gl_PointCoord);\n";
      }
    }
    for (size_t k = 0; k < lines_.size(); ++k) o += (k ? "\n" : "") + lines_[k];
    o += "\n";
    if (outputs.contains("oC0")) o += std::string("\t") + kAlphaTest + "\n";
    for (const std::string& x : outputs) o += "\tu" + x + "=" + x + ";\n";
    if (!pixel_) {
      o += "\tgl_Position=vec4(oPos.xy*schermo.xy+schermo.zw*oPos.w,oPos.z*zeta.x+oPos.w*zeta.y,oPos.w);\n";
    }
    if (written_.contains("oD")) o += "\tgl_FragDepth=oD.x;\n";
    return o + "}\n";
  }

  using Literal = std::pair<u32, std::array<u32, 4>>;
  std::vector<std::pair<u32, u32>> attributes, streams;  // destination and swizzle of the first fetch of each
  const std::vector<Literal>& literals() const { return literals_; }
  const std::vector<std::pair<u32, std::string>>& textures() const { return textures_; }
  u32 constant_count() const { return u32(last_constant_ + 1); }

 private:
  static constexpr char kXyzw[] = "xyzw";

  void Put(const std::string& line) { lines_.push_back(std::string(indent_, '\t') + line); }

  std::string Register(u32 r, bool relative = false) {
    registers_ = std::max({registers_, r + 1, relative ? 32u : 0u});
    return "r[" + Str(r) + (relative ? "+aL]" : "]");
  }

  std::string Constant(u32 r, bool relative, bool a0) {
    const std::string block = pixel_ ? "PC" : "VC";
    const bool literal = std::ranges::find(literals_, r, &Literal::first) != literals_.end();
    last_constant_ = std::max(last_constant_, relative ? 255 : literal ? -1 : int(r));
    if (!relative) return literal ? "c" + Str(r) : block + "[" + Str(r) + "]";
    const std::string i = Str(r) + (a0 ? "+a0" : "+aL");
    return "(uint(" + i + ")<256u?" + block + "[" + i + "]:vec4(0))";
  }

  std::string Boolean(u64 control) {
    return (control >> 42 & 1 ? "BIT(" : "!BIT(") + Str(control >> 34 & 255) + ")";
  }

  static std::string Mask(u32 mask) {
    std::string text;
    for (u32 k = 0; k < 4; ++k) {
      if (mask >> k & 1) text += kXyzw[k];
    }
    return text;
  }

  void Alu(u32 a, u32 b, u32 c) {
    const u32 vector_op = c >> 24 & 31, scalar_op = a >> 26;
    const u32 vector_mask = a >> 16 & 15, scalar_mask = a >> 20 & 15;
    const bool exports = a >> 15 & 1, a0 = b >> 29 & 1;
    const u32 temporary[] = {c >> 31 & 1, c >> 30 & 1, c >> 29 & 1}, source[] = {c >> 16 & 255, c >> 8 & 255, c & 255};
    const u32 swizzle[] = {b >> 16 & 255, b >> 8 & 255, b & 255}, negate[] = {b >> 26 & 1, b >> 25 & 1, b >> 24 & 1};
    const u32 first = b >> 31 & 1, second = b >> 30 & 1;
    const u32 relative[] = {first, temporary[0] ? first : second, temporary[0] && temporary[1] ? first : second};
    const bool mixed = scalar_op >= 42 && scalar_op <= 47;  // a constant and a register in one operand
    const auto operand = [&](u32 i, std::initializer_list<u32> components, int only = -1) {
      std::string x;
      bool absolute;
      if (only >= 0) {
        x = Register(only);
        absolute = a >> 7 & 1;
      } else if (temporary[i] && !(i == 2 && mixed && *components.begin() == 3 && components.size() == 1)) {
        x = Register(source[i] & 63, source[i] >> 6 & 1);
        absolute = source[i] >> 7;
      } else {
        x = Constant(source[i], relative[i], a0);
        absolute = a >> 7 & 1;
      }
      std::string z;
      for (const u32 k : components) z += kXyzw[((swizzle[i] >> 2 * k) + k) & 3];
      if (z != "xyzw") x += "." + z;
      return (negate[i] ? "-" : "") + (absolute ? "abs(" + x + ")" : negate[i] ? "(" + x + ")" : x);
    };
    std::vector<std::string> after;
    if (vector_op >= 20 && vector_op < 28) {
      const std::string A = operand(0, {0, 1, 2, 3}), B = operand(1, {0, 1, 2, 3});
      if (vector_op < 24) {
        static constexpr const char* kTest[] = {"==", "!=", ">", ">="};
        const std::string test = kTest[vector_op - 20];
        Put("vec4 A=vec4(" + A + "),B=vec4(" + B + ");vec4 v=vec4((A.x==0.&&B.x" + test + "0.?-1.:A.x)+1.);");
        after.push_back("p0=A.w==0.&&B.w" + test + "0.;");
      } else {
        static constexpr const char* kTest[] = {"equal", "greaterThan", "greaterThanEqual", "notEqual"};
        Put(std::string("bool k=any(") + kTest[vector_op - 24] + "(" + A + "," + B + "));vec4 v=vec4(k);");
        after.push_back("if(k)SCARTA;");
      }
    } else if (vector_mask || vector_op == 29) {
      Check(vector_op < std::size(kVector), "vector instruction");
      std::string text = kVector[vector_op], line = "vec4 v=", o[3];
      const u32 count = (vector_op >= 8 && vector_op <= 10) || vector_op == 18                     ? 1
                        : (vector_op >= 11 && vector_op <= 14) || vector_op == 17 ? 3
                                                                                  : 2;
      for (u32 i = 0; i < count; ++i) o[i] = operand(i, {0, 1, 2, 3});
      if (vector_op == 2 && o[0] == o[1]) text = "A";
      for (const char k : text) line += k >= 'A' && k <= 'C' ? o[k - 'A'] : std::string(1, k);
      Put(line + ";");
    }
    const bool scalar = scalar_op != 50, saturate = a >> 25 & 1;
    if (scalar) {
      Check(scalar_op < std::size(kScalar) && *kScalar[scalar_op], "scalar instruction");
      const std::string A = operand(2, {3});
      const std::string B = operand(2, {0}, mixed ? int((scalar_op & 1) | temporary[2] << 1 | (swizzle[2] & 0x3C)) : -1);
      Put("float a=" + A + ",b=" + B + ";float q=" + (scalar_op == 5 && A == B ? "a" : kScalar[scalar_op]) + ";");
      if (scalar_op >= 27 && scalar_op <= 32) after.push_back(std::string("p0=") + kSetPredicate[scalar_op - 27] + ";");
      if (scalar_op == 23 || scalar_op == 24) {
        after.push_back(std::string("a0=int(clamp(floor(a") + (scalar_op == 23 ? "+.5" : "") + "),-256.,255.));");
      }
      Put(saturate ? "ps=clamp(q,0.,1.);" : "ps=q;");
    } else if (scalar_mask && saturate) {
      Put("ps=clamp(ps,0.,1.);");
    }
    std::string target, scalar_target;
    u32 vector_part = vector_mask, scalar_part = scalar_mask, zeros = 0, ones = 0;
    if (exports) {
      const u32 e = a & 63;
      vector_part = vector_mask & ~scalar_mask;
      scalar_part = scalar_mask & ~vector_mask;
      ones = vector_mask & scalar_mask;
      zeros = a >> 14 & 1 ? 15 & ~(vector_mask | scalar_mask) : 0;
      if (pixel_) {
        Check(e < 4 || e == 61, "pixel shader output");
        target = e == 61 ? "oD" : "oC" + Str(e);
      } else {
        target = e == 62 ? "oPos" : "o" + Str(e);
      }
      written_.insert(target);
    } else {
      target = Register(a & 63, a >> 6 & 1);
    }
    if (vector_part) {
      Put(target + "." + Mask(vector_part) + "=" + (a >> 24 & 1 ? "clamp(v,0.,1.)" : "v") + "." + Mask(vector_part) + ";");
    }
    if (scalar_part) {
      Put((exports ? target : Register(a >> 8 & 63, a >> 14 & 1)) + "." + Mask(scalar_part) + "=vec4(ps)." +
          Mask(scalar_part) + ";");
    }
    if (zeros) Put(target + "." + Mask(zeros) + "=vec4(0)." + Mask(zeros) + ";");
    if (ones) Put(target + "." + Mask(ones) + "=vec4(1)." + Mask(ones) + ";");
    for (const std::string& line : after) Put(line);
  }

  void WriteFetch(u32 a, u32 b, const std::string& value) {
    const std::string r = Register(a >> 12 & 63);
    Put("vec4 f=" + value + ";" + (condition_.empty() ? "" : "if(" + condition_ + "){"));
    std::string to, from;
    for (u32 k = 0; k < 4; ++k) {
      const u32 z = b >> 3 * k & 7;
      if (z < 4) {
        to += kXyzw[k];
        from += kXyzw[z];
      }
    }
    if (!to.empty()) Put(r + "." + to + "=f." + from + ";");
    for (u32 k = 0; k < 4; ++k) {
      const u32 z = b >> 3 * k & 7;
      if (z == 4 || z == 5) Put(r + "." + kXyzw[k] + "=" + Str(z - 4) + ".;");
    }
    if (!condition_.empty()) Put("}");
  }

  void Fetch(u32 a, u32 b, u32 c, u32 address) {
    const u32 op = a & 31;
    const std::string source = Register(a >> 5 & 63), when = condition_.empty() ? "" : "if(" + condition_ + ")";
    if (op == 0) {
      const Use use = elements_.at(address);
      Check(!(a >> 11 & 1), "relative vertex fetch");
      const bool by_index = !(a >> 5 & 63) && !(a >> 30) && index_intact_;
      std::vector<Use>& list = by_index ? attributes_ : streams_;
      const size_t k = std::ranges::find(list, use) - list.begin();
      if (k == list.size()) {
        list.push_back(use);
        (by_index ? attributes : streams).emplace_back(a >> 12 & 63, b & 4095);
      }
      const std::string r = Register(a >> 12 & 63);
      const std::string value = by_index ? "i" + Str(k) : "leggi(D" + Str(k) + "," + source + "." + kXyzw[a >> 30] + ")";
      Put(when + r + "=scambia(" + value + "," + (by_index ? "S" : "Z") + Str(k) + "," + r + ");");
      return;
    }
    const std::string n = Str(a >> 20 & 31);
    const u32 dimension = c >> 14 & 3;
    std::string swizzle;
    for (u32 k = 0; k < 3; ++k) swizzle += kXyzw[a >> (26 + 2 * k) & 3];
    if (op == 24) {
      Put(when + "lod=" + source + "." + swizzle[0] + ";");
      return;
    }
    static constexpr const char* kShape[] = {"2D", "2D", "3D", "Cube"};
    const auto known = std::ranges::find(textures_, a >> 20 & 31, &std::pair<u32, std::string>::first);
    if (known == textures_.end()) textures_.emplace_back(a >> 20 & 31, kShape[dimension]);
    else Check(known->second == kShape[dimension], "texture with two shapes");
    const std::string T = "t" + n, size = "vec2(DIM(" + n + "u," + T + "))", xy = source + "." + swizzle.substr(0, 2);
    double offset[3];
    for (u32 k = 0; k < 3; ++k) offset[k] = Signed(c >> (16 + 5 * k) & 31, 5) / 2.0;
    const bool pixels = a >> 25 & 1;
    Check(!(c & 1), "texture gradients");
    if (op == 19) {
      Check(dimension == 1, "texture weights");
      WriteFetch(a, b, "vec4(fract(" + xy + "*" + size + "+vec2(" + Number(offset[0]) + "," + Number(offset[1]) + ")-.5),0,0)");
      return;
    }
    Check(op == 1, "fetch instruction");
    const double bias = Signed(c >> 2 & 127, 7) / 16.0;
    const bool computed = b >> 28 & 1, from_register = b >> 29 & 1, point = !(b >> 12 & 63), automatic = computed && pixel_;
    Check(!(computed && from_register), "two texture levels");
    const std::string lod = (from_register ? "lod" : "0.") + (bias ? "+" + Number(bias) : "");
    std::string u;
    if (dimension == 3) {
      u = "direzione(" + source + "." + swizzle + ")";
    } else if (dimension != 1) {
      Check(!pixels && !offset[0] && !offset[1] && !offset[2], "texture offset");
      u = dimension == 2 ? source + "." + swizzle : "vec2(" + source + "." + swizzle[0] + ",.5)";
    } else {
      constexpr double kNudge = 1.5 / 1024;
      u = xy;
      if (offset[0] || offset[1]) {
        u = pixels ? "(" + u + "+vec2(" + Number(offset[0]) + "," + Number(offset[1]) + "))"
                   : "(" + u + "+vec2(" + Number(offset[0] + kNudge) + "," + Number(offset[1] + kNudge) + ")/" + size + ")";
      }
      if (pixels && point) {
        Check(!automatic, "texture level");
        WriteFetch(a, b, "agg(" + n + "u,PUNTO(" + T + ",ivec2(floor(" + u + "+" + Number(kNudge) + ")),int(" + lod + ")))");
        return;
      }
      if (pixels) u = "(" + u + "/" + size + ")";
    }
    std::string value;
    if (dimension == 2) {
      Check(automatic && !bias, "stacked texture level");
      value = "PILA(" + T + ",t31," + u + ")";
    } else if (!automatic) {
      value = "LOD(" + T + "," + u + "," + lod + ")";
    } else {
      value = bias ? "TEXB(" + T + "," + u + "," + Number(bias) + ")" : "TEX(" + T + "," + u + ")";
    }
    WriteFetch(a, b, "agg(" + n + "u," + value + ")");
  }

  void Body() {
    u32 limit = u32(w_.size()) / 3;
    std::vector<u64> controls;
    for (u32 i = 0; i < limit; ++i) {
      const u32 a = w_[3 * i], m = w_[3 * i + 1], z = w_[3 * i + 2];
      for (const u64 q : {a | u64(m & 0xFFFF) << 32, m >> 16 | u64(z) << 16}) {
        controls.push_back(q);
        if (IsExec(q) && (q & 0xFFF)) limit = std::min(limit, u32(q & 0xFFF));
      }
    }
    std::map<u32, u32> jumps;
    bool ended = false;
    u32 elses = 0;
    for (u32 pc = 0; pc < controls.size(); ++pc) {
      const u64 q = controls[pc];
      if (const auto jump = jumps.find(pc); jump != jumps.end()) {
        for (u32 k = 0; k < jump->second; ++k) {
          --indent_;
          if (ended) {
            Put("}else{");
            ++indent_;
            ++elses;
            ended = false;
          } else {
            Put("}");
          }
        }
        jumps.erase(jump);
      }
      const u32 o = u32(q >> 44);
      if (o == 0 || o == 12 || o == 15) continue;
      Check(!ended, "code after the end");
      if (IsExec(q)) {
        const bool guarded = o == 13 || o == 14, predicated = o == 5 || o == 6;
        const std::string predicate = predicated ? "g" + Str(pc) : "";
        if (predicated) Put("bool " + predicate + "=" + (q >> 42 & 1 ? "" : "!") + "p0;");
        if (guarded) {
          Put("if(" + Boolean(q) + "){");
          ++indent_;
        }
        for (u32 k = 0; k < (q >> 12 & 7); ++k) {
          const u32 address = u32(q & 0xFFF) + k;
          const u32 a = w_.at(3 * address), b = w_.at(3 * address + 1), c = w_.at(3 * address + 2);
          const bool fetch = q >> (16 + 2 * k) & 1, conditional = b >> (fetch ? 31 : 28) & 1;
          const bool value = fetch ? c >> 31 : b >> 27 & 1;
          const u32 vector_op = c >> 24 & 31;
          if (!fetch && !(a >> 16 & 0xFF) && a >> 26 == 50 && !(vector_op >= 20 && vector_op < 30) && !(a >> 14 & 1)) continue;
          condition_ = predicate;
          if (conditional) condition_ += std::string(condition_.empty() ? "" : "&&") + (value ? "p0" : "!p0");
          Put(!condition_.empty() && !fetch ? "if(" + condition_ + "){" : "{");
          ++indent_;
          if (fetch) Fetch(a, b, c, address);
          else Alu(a, b, c);
          --indent_;
          Put("}");
          // Whether r0.x stops being the vertex index.
          const bool touched = fetch ? (a & 31) != 24 && !(a >> 12 & 63) && (b & 7) != 7
                                     : !(a >> 15 & 1) && (((a >> 16 & 1) && !(a & 63)) || ((a >> 20 & 1) && !(a >> 8 & 63)) ||
                                                          (a >> 6 & 1) || (a >> 14 & 1));
          if (touched) index_intact_ = false;
        }
        if (guarded) {
          --indent_;
          Put("}");
        }
        ended = (o == 2 || o == 6 || o == 14) && !guarded && !predicated;
      } else if (o == 7) {
        const u32 n = q >> 16 & 31;
        Check(!(q >> 13 & 1), "relative loop");
        index_intact_ = false;
        const auto known = integers_.find(int(n));
        Put((known == integers_.end() ? "{uint L=CICLO(" + Str(n) + ")" : "{const uint L=" + Str(known->second) + "u") +
            ";aL=int(L>>8&255u);for(uint n=L&255u;n>0u;n--){");
        ++indent_;
      } else if (o == 8) {
        Check(!(q >> 21 & 1), "predicated loop");
        Put("aL+=bitfieldExtract(int(L),16,8);");
        --indent_;
        Put("}}");
      } else if (o == 11) {
        const u32 to = q & 0x1FFF;
        Check(to > pc && !(q >> 13 & 1), "jump back");
        Put(std::string("if(") + (q >> 42 & 1 ? "!" : "") + (q >> 14 & 1 ? "p0" : "BIT(" + Str(q >> 34 & 255) + ")") + "){");
        ++indent_;
        ++jumps[to];
      } else {
        Check(false, "control instruction");
      }
    }
    Check(jumps.empty(), "jump outside");
    for (; elses; --elses) {
      --indent_;
      Put("}");
    }
  }

  bool pixel_;
  std::vector<u32> w_;
  u32 parameter_ = 0, registers_ = 0;
  int last_constant_ = -1;
  std::map<u32, Use> elements_;
  std::vector<std::pair<Use, u32>> interpolators_;
  std::vector<Literal> literals_;
  std::map<int, u32> integers_;
  std::vector<std::pair<u32, std::string>> textures_;
  std::vector<Use> attributes_, streams_;
  std::set<std::string> written_;
  std::vector<std::string> lines_;
  int indent_ = 1;
  std::string condition_;
  bool index_intact_ = true;  // r0.x still holds the vertex index
};

/**
 * Corrections to single shaders. The Xbox draws the 720 lines in bands, and some shaders take that into account.
 *
 * - All: the shadow mask is read at line / 484, the height of a band. Here the image is whole: line / 720.
 * - Terrain (pixel 72 and 100): four layers have a mip bias of -2 and -1.125, which shimmers in the distance. Limited to
 *   -0.5.
 * - Clipping (vertex 207 and 216): the sky in the reflection and the mask of the boats' inside are cut by the clip planes.
 *   shortcut: only these two write clip distances, add the others if something shows through the water.
 * - Normals: the local lights (vertex 189, 204 and 219), the vehicles' fake shadow (165) and the ground marks read the
 *   normals at a line scaled to the band. Here the light and the normals share the same line.
 */
void Correct(u32 index, bool pixel, std::string& g) {
  const std::string row = Number(1.0 / 720);
  ReplaceAll(g, "0.00206611561588943", row);
  ReplaceAll(g, "0.002064043190330267", row);
  if (pixel) {
    if (index != 72 && index != 100) return;
    const std::regex biased(R"((TEXB\(t[1467],[^;]*?,)-[0-9.]+\))");
    Check(std::distance(std::sregex_iterator(g.begin(), g.end(), biased), {}) == 4, "terrain shader");
    g = std::regex_replace(g, biased, "$1-0.5)");
    return;
  }
  if (index == 207 || index == 216) {
    const std::string position = "\tgl_Position=";
    Check(ReplaceAll(g, position, "\tfor(int k=0;k<6;k++)gl_ClipDistance[k]=dot(oPos,piano[k]);\n" + position) == 1, "clipped shader");
    g.insert(g.find("void main(){"), "out gl_PerVertex{vec4 gl_Position;float gl_ClipDistance[6];};\n");
  }
  if (index == 189 || index == 204 || index == 219) {
    const std::string whole = "dot(vec4(0.,-.5,0.,.5+.125/360.),";
    Check(ReplaceAll(g, "dot(VC[21],", whole) + ReplaceAll(g, "dot(VC[35],", whole) == 2, "light shader");
    Check(ReplaceAll(g, "VC[36]", "vec4(1.,0.,0.,1.)") == 2, "light shape");
  } else if (index == 165) {
    Check(ReplaceAll(g, "r[0].zyxx;", "r[0].zyyy;") == 1, "shadow shader");
  } else if (g.find("dot(VC[35],") != std::string::npos) {
    Check(ReplaceAll(g, "dot(VC[35],", "dot(VC[21],") == 1, "decal shader");
  }
}

}  // namespace

std::vector<ConvertedShader> ConvertShaders(std::span<const std::vector<u8>> files) {
  std::vector<Container> found;
  for (const std::vector<u8>& file : files) FindContainers(file, found);
  std::set<std::vector<u8>> known;
  std::vector<ConvertedShader> shaders;
  for (const Container& container : found) {
    if (!known.insert(container.data).second) continue;
    Converter converter(container);
    ConvertedShader& shader = shaders.emplace_back();
    shader.index = u32(shaders.size() - 1);
    shader.pixel = container.pixel;
    shader.key = Key(container.pixel, container.code);
    shader.glsl = converter.Convert();
    Correct(shader.index, shader.pixel, shader.glsl);
    shader.constant_count = converter.constant_count();
    shader.attributes = converter.attributes;
    shader.streams = converter.streams;
    shader.literals = converter.literals();
    for (const auto& [n, shape] : converter.textures()) shader.textures.emplace_back(n, shape == "Cube" ? 3 : 1);
    for (const auto& [n, shape] : converter.textures()) {
      if (shape == "3D") shader.textures.emplace_back(31, 4 | n << 8);
    }
  }
  // Vertex shaders whose outputs D3D drops when the pixel shader does not read them: key of the short microcode, whole shader.
  for (const auto& [key, index] : {std::pair<u64, u32>{0x379390EC3A92797A, 193}, {0x0DB76AF54D35F35E, 348}}) {
    Check(index < shaders.size(), "shaders missing");
    ConvertedShader copy = shaders[index];
    copy.key = key;
    shaders.push_back(std::move(copy));
  }
  return shaders;
}

}  // namespace rex::gpu::vulkan
