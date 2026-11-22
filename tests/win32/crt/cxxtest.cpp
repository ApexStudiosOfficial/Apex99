extern "C" int printf(const char*,...);
class type_info { public: virtual ~type_info(); const char* name() const; private: void*_d; char _n[1]; };
namespace std { using ::type_info; }
struct Obj { int id; Obj(int i):id(i){} ~Obj(){ printf("dtor %d\n",id); } };
struct Err { int code; Err(int c):code(c){} };
struct Base { virtual ~Base(){} }; struct Derived: Base { int v; Derived():v(9){} };
static void thrower(int k){ Obj o(k); if(k==1) throw 42; if(k==2) throw Err(77); throw "text"; }
int main(){
  int ok=0;
  try { thrower(1); } catch(int v){ printf("caught int %d\n",v); ok+=v==42; }
  try { thrower(2); } catch(Err&e){ printf("caught Err %d\n",e.code); ok+=e.code==77; }
  try { thrower(3); } catch(const char*s){ printf("caught str %s\n",s); ok++; }
  try { try { thrower(1); } catch(int){ printf("rethrow\n"); throw; } } catch(...){ printf("caught ...\n"); ok++; }
  Base*b=new Derived; Derived*d=dynamic_cast<Derived*>(b); ok+= d && d->v==9;
  printf("typeid: %s\n", typeid(*b).name());
  delete b;
  printf("CXX RESULT ok=%d/5\n",ok);
  return 0;
}
