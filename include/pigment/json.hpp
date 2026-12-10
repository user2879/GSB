#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pigment::json {

class Value {
public:
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string str;
  std::vector<Value> arr;
  std::vector<std::pair<std::string, Value>> obj;

  const Value* find(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& entry : obj) {
      if (entry.first == key) return &entry.second;
    }
    return nullptr;
  }
  Value* findMutable(const std::string& key) {
    if (type != Type::Object) return nullptr;
    for (auto& entry : obj) {
      if (entry.first == key) return &entry.second;
    }
    return nullptr;
  }
  const Value& at(const std::string& key) const {
    const Value* v = find(key);
    if (!v) throw std::runtime_error("missing JSON key: " + key);
    return *v;
  }
  std::string asString(const std::string& fallback = {}) const {
    if (type == Type::String) return str;
    if (type == Type::Number) return formatNumber(number);
    if (type == Type::Bool) return boolean ? "true" : "false";
    return fallback;
  }
  long double asNumber(long double fallback = 0.0L) const {
    if (type == Type::Number) return static_cast<long double>(number);
    if (type == Type::Bool) return boolean ? 1.0L : 0.0L;
    if (type == Type::String) {
      try { return std::stold(str); } catch (...) {}
    }
    return fallback;
  }
  int asInt(int fallback = 0) const {
    if (type == Type::Number) return static_cast<int>(std::llround(number));
    if (type == Type::String) { try { return std::stoi(str); } catch (...) {} }
    return fallback;
  }
  static std::string formatNumber(double x) {
    if (!std::isfinite(x)) return "null";
    char buf[40];
    int n = std::snprintf(buf, sizeof(buf), "%.17g", x);
    return n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string("0");
  }
};

class Parser {
public:
  explicit Parser(const std::string& text) : s_(text) {}
  Value parse() { skip(); Value v = value(); skip(); if (pos_ != s_.size()) throw err("trailing"); return v; }
private:
  const std::string& s_;
  size_t pos_ = 0;
  std::runtime_error err(const std::string& m) const { return std::runtime_error("JSON offset " + std::to_string(pos_) + ": " + m); }
  char peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
  char get() { if (pos_ >= s_.size()) throw err("eof"); return s_[pos_++]; }
  void skip() { while (pos_ < s_.size() && (s_[pos_]==' '||s_[pos_]=='\t'||s_[pos_]=='\n'||s_[pos_]=='\r')) ++pos_; }
  void expect(char c) { skip(); if (peek()!=c) throw err(std::string("expected ")+c); ++pos_; }
  Value value() {
    skip(); char c=peek();
    if (c=='{') return object();
    if (c=='[') return array();
    if (c=='"') { Value v; v.type=Value::Type::String; v.str=string(); return v; }
    if (c=='t'||c=='f') return boolv();
    if (c=='n') { if (s_.compare(pos_,4,"null")==0){pos_+=4; return Value{};} throw err("null"); }
    if (c=='-'||(c>='0'&&c<='9')) return number();
    throw err("unexpected char");
  }
  Value object() {
    Value v; v.type=Value::Type::Object; get(); skip();
    if (peek()=='}'){get(); return v;}
    for (;;) {
      skip(); if (peek()!='"') throw err("key");
      std::string key=string(); expect(':');
      v.obj.emplace_back(std::move(key), value());
      skip(); char sep=get();
      if (sep==',') continue;
      if (sep=='}') break;
      throw err("object separator");
    }
    return v;
  }
  Value array() {
    Value v; v.type=Value::Type::Array; get(); skip();
    if (peek()==']'){get(); return v;}
    for (;;) { v.arr.push_back(value()); skip(); char sep=get(); if(sep==',')continue; if(sep==']')break; throw err("array separator"); }
    return v;
  }
  std::string string() {
    get(); std::string out;
    while (true) {
      if (pos_>=s_.size()) throw err("string eof");
      char c=s_[pos_++];
      if (c=='"') break;
      if (c!='\\') { out.push_back(c); continue; }
      char e=get();
      switch(e) {
        case '"': out.push_back('"'); break; case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break; case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break; case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break; case 't': out.push_back('\t'); break;
        case 'u': {
          if (pos_+4>s_.size()) throw err("unicode");
          unsigned code=0;
          for(int i=0;i<4;i++){ char h=s_[pos_++]; code<<=4; if(h>='0'&&h<='9')code|=h-'0'; else if(h>='a'&&h<='f')code|=h-'a'+10; else if(h>='A'&&h<='F')code|=h-'A'+10; else throw err("hex"); }
          if(code<0x80) out.push_back(char(code));
          else if(code<0x800){ out.push_back(char(0xC0|(code>>6))); out.push_back(char(0x80|(code&63))); }
          else { out.push_back(char(0xE0|(code>>12))); out.push_back(char(0x80|((code>>6)&63))); out.push_back(char(0x80|(code&63))); }
          break;
        }
        default: throw err("escape");
      }
    }
    return out;
  }
  Value boolv() {
    if (s_.compare(pos_,4,"true")==0){pos_+=4; Value v;v.type=Value::Type::Bool;v.boolean=true;return v;}
    if (s_.compare(pos_,5,"false")==0){pos_+=5; Value v;v.type=Value::Type::Bool;v.boolean=false;return v;}
    throw err("bool");
  }
  Value number() {
    size_t start=pos_;
    if(peek()=='-') ++pos_;
    while(pos_<s_.size()) { char c=s_[pos_]; if((c>='0'&&c<='9')||c=='.'||c=='e'||c=='E'||c=='+'||c=='-') ++pos_; else break; }
    Value v; v.type=Value::Type::Number;
    std::string token=s_.substr(start,pos_-start);
    char* end=nullptr;
    double parsed=std::strtod(token.c_str(), &end);
    v.number = (end==token.c_str()) ? 0.0 : parsed;
    return v;
  }
};

inline Value parse(const std::string& text) { return Parser(text).parse(); }

inline void quote(std::string& out, const std::string& x) {
  out.push_back('"');
  for (unsigned char c : x) {
    switch(c){case '"':out+="\\\"";break;case '\\':out+="\\\\";break;case '\b':out+="\\b";break;case '\f':out+="\\f";break;case '\n':out+="\\n";break;case '\r':out+="\\r";break;case '\t':out+="\\t";break;default:if(c<0x20){char b[8];snprintf(b,sizeof(b),"\\u%04x",c);out+=b;}else out.push_back(char(c));}
  }
  out.push_back('"');
}
inline std::string dump(const Value& v, int indent=0) {
  std::string out; auto pad=[&](int n){ out.append(size_t(n*2),' '); };
  switch(v.type){
    case Value::Type::Null: out+="null"; break;
    case Value::Type::Bool: out+=v.boolean?"true":"false"; break;
    case Value::Type::Number: out+=Value::formatNumber(v.number); break;
    case Value::Type::String: quote(out,v.str); break;
    case Value::Type::Array:
      if(v.arr.empty()){out+="[]";break;} out+="[\n";
      for(size_t i=0;i<v.arr.size();++i){pad(indent+1);out+=dump(v.arr[i],indent+1);if(i+1<v.arr.size())out.push_back(',');out.push_back('\n');}
      pad(indent);out+="]"; break;
    case Value::Type::Object:
      if(v.obj.empty()){out+="{}";break;} out+="{\n";
      for(size_t i=0;i<v.obj.size();++i){pad(indent+1);quote(out,v.obj[i].first);out+=": ";out+=dump(v.obj[i].second,indent+1);if(i+1<v.obj.size())out.push_back(',');out.push_back('\n');}
      pad(indent);out+="}"; break;
  }
  return out;
}

} // namespace pigment::json
