/* ============================================================================
   CRAFTPUTER — Minecraft-like для M5Cardputer / Cardputer ADV
   ФАЙЛ: src/main.cpp — вставить целиком, ничего не удалять и не менять.

   Управление:
     W/A/S/D — ходьба
     ',' и '.' — поворот камеры влево/вправо
     ';' и '/' — наклон камеры вверх/вниз
     ПРОБЕЛ — прыжок / плыть вверх / подъем в воде
     Q (держать) — ломать блок / бить моба
     E — поставить блок
     1..8 — выбрать слот хотбара
     TAB — открыть/закрыть крафт
     G — съесть еду (если она выбрана в хотбаре)
     fn — присед (медленная ходьба)
     Del (Backspace) — пауза (Resume / Save & Exit / Quit)
   ========================================================================== */

#include <M5Cardputer.h>
#include <SD.h>
#include <SPI.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <string.h>
#include <vector>

// ---------------- настройки мира ----------------
#define WW 64 // ширина мира
#define WD 64 // глубина мира
#define WH 32 // высота мира
#define SEA 12 // уровень воды
#define KPROJ 95.0f // масштаб проекции
#define MAXDIST 36.0f // дальность прорисовки
#define NSL 32 // размер инвентаря
#define DAYLEN 240.0f // длина суток в секундах

enum Blk {AIR=0,GRASS,DIRT,STONE,WOOD,LEAVES,SAND,WATER,
          COAL_O,IRON_O,GOLD_O,DIAM_O,PLANKS,COBBLE,GLASS,TORCH,
          BEDROCK,CHEST,GRAVEL,NBLK};
enum Itm {I_WPICK=100,I_SPICK,I_IPICK,I_DPICK,I_SWORD,
          I_FOOD,I_IRON,I_GOLD,I_DIAM,I_COAL,I_STICK};

// ---------------- цвета блоков (RGB565) ----------------
static const uint16_t colTop[NBLK] = { // цвет верхней грани
  0, 0x3CE6, 0x7266, 0x7BEF, 0x6224, 0x2344, 0xD66F, 0x1AC8,
  0x5A6A, 0xA9AA, 0xC5E0, 0x4EBA, 0xA409, 0x6B6B, 0xBDF7, 0xF627,
  0x4208, 0x82C4, 0x94B2 };
static const uint16_t colSide[NBLK] = { // цвет боковых граней
  0, 0x7266, 0x6A5F, 0x6F6F, 0x5A33, 0x1C33, 0xC8C0, 0x1AC8,
  0x4A50, 0x8A8A, 0xA050, 0x40A0, 0x8A09, 0x5A5A, 0xA5B7, 0xE000,
  0x3104, 0x7A84, 0x84B2 };

static const char* itemNames[] = {
  "AIR","GRASS","DIRT","STONE","WOOD","LEAVES","SAND","WATER",
  "COAL ORE","IRON ORE","GOLD ORE","DIAMOND ORE","PLANKS","COBBLE",
  "GLASS","TORCH","BEDROCK","CHEST","GRAVEL",
  "W PICK","STONE PICK","IRON PICK","DIAM PICK","SWORD",
  "FOOD","IRON INGOT","GOLD INGOT","DIAMOND","COAL","STICK" };
static const char* itemName(int id){
  static char buf[24];
  if (id>=0 && id<NBLK) return itemNames[id];
  if (id>=100 && id<=110) return itemNames[id-100+19];
  snprintf(buf,24,"ITEM %d",id); return buf;
}
static bool isBlockItem(int id){ return id>0 && id<NBLK; }

// ---------------- твёрдость блоков и дроп ----------------
// tier: 0 = руки, 1 = деревянная кирка, 2 = каменная, 3 = железная
struct MInfo { float hard; int needTier; int drop; };
static const MInfo minfo[NBLK] = {
  {0,0,0},{0.5f,0,DIRT},{0.5f,0,DIRT},{1.5f,1,COBBLE},{1.2f,0,WOOD},
  {0.2f,0,AIR},{0.4f,0,SAND},{0,0,AIR},{2.0f,1,I_COAL},{2.2f,2,IRON_O},
  {2.2f,3,GOLD_O},{2.5f,3,I_DIAM},{1.0f,0,PLANKS},{1.6f,1,COBBLE},
  {0.3f,0,GLASS},{0.05f,0,TORCH},{1e9f,0,AIR},{0.8f,0,CHEST},{0.5f,0,GRAVEL} };

static float toolMult(int held){
  if (held==I_WPICK) return 3.0f;
  if (held==I_SPICK) return 5.0f;
  if (held==I_IPICK) return 8.0f;
  if (held==I_DPICK) return 12.0f;
  if (held==I_SWORD) return 1.5f;
  return 1.0f;
}

// ---------------- состояние игры ----------------
uint8_t* world = nullptr; // весь мир, 64*64*32 = 128 КБ в PSRAM
uint16_t* fb = nullptr; // кадр 240x135 в PSRAM

struct World {
  uint32_t seed; float dayT; int nights;
  float px,py,pz,yaw,pitch; int hp;
};
World w;
static float dayF = 1.0f; // 1 = день, 0 = ночь

struct Slot { uint8_t id, cnt; };
Slot inv[NSL];
int hotSel = 0; // выбранный слот хотбара
int lastSlot = 0; // слот мира для сохранения

struct Mob {
  float x,y,z,vx,vy,vz; uint8_t type; int8_t hp;
  float dir, spd, t, fuse; bool alive;
};
Mob mobs[24];
int mobCount = 0;

struct Arrow { float x,y,z,vx,vy,vz; bool alive; };
Arrow arrows[8];

struct TorchP { int16_t x,y,z; };
std::vector<TorchP> torches; // список факелов (от них не спавнятся мобы)

enum Mode { M_MENU, M_GAME, M_PAUSE, M_CRAFT, M_DEAD };
Mode mode = M_MENU;
int menuCur = 0;
bool sdOK = false;
float mineProg = 0;
int mineTargetX=-1, mineTargetY=-1, mineTargetZ=-1;
float atkCd = 0;
float dmgFlash = 0;
unsigned long lastMs = 0;
float nightSpawnT = 0;
int OX = 0, OY = 0; // центрирование картинки на экране ADV

// ---------------- утилиты ----------------
static inline int idx(int x,int y,int z){ return (y*WD+z)*WW+x; }
uint8_t getB(int x,int y,int z){
  if (x<0||x>=WW||z<0||z>=WD) return STONE;
  if (y<0) return BEDROCK;
  if (y>=WH) return AIR;
  return world[idx(x,y,z)];
}
void setB(int x,int y,int z,uint8_t b){
  if (x<0||x>=WW||z<0||z>=WD||y<0||y>=WH) return;
  world[idx(x,y,z)] = b;
}
static inline int fl(float v){ return (int)floorf(v); }

static inline uint16_t dimc(uint16_t c,float f){
  int r=(c>>11)&31,g=(c>>5)&63,b=c&31;
  r=(int)(r*f); g=(int)(g*f); b=(int)(b*f);
  if(r>31)r=31; if(g>63)g=63; if(b>31)b=31;
  return (uint16_t)((r<<11)|(g<<5)|b);
}
static inline uint16_t mixc(uint16_t a,uint16_t b,float f){
  int r=(int)(((a>>11)&31)*(1-f)+((b>>11)&31)*f);
  int g=(int)(((a>>5)&63)*(1-f)+((b>>5)&63)*f);
  int bl=(int)((a&31)*(1-f)+(b&31)*f);
  return (uint16_t)((r<<11)|(g<<5)|bl);
}

// ---------------- шум для генерации ----------------
uint32_t hashU(uint32_t n){
  n = (n ^ 61u) ^ (n >> 16);
  n *= 9u; n ^= n >> 4;
  n *= 0x27d4eb2du; n ^= n >> 15;
  return n;
}
uint32_t hash2(int x,int z){
  return hashU((uint32_t)x*374761393u + (uint32_t)z*668265263u + w.seed);
}
uint32_t hash3(int x,int y,int z){
  return hashU((uint32_t)x*374761393u + (uint32_t)y*3266489917u
               + (uint32_t)z*668265263u + w.seed);
}
static float fr01(uint32_t h){ return (h & 0xFFFFFF) / 16777215.0f; }

static float vnoise2(float x,float z){
  int xi=fl(x), zi=fl(z); float xf=x-xi, zf=z-zi;
  xf=xf*xf*(3-2*xf); zf=zf*zf*(3-2*zf);
  float a=fr01(hash2(xi,zi)), b=fr01(hash2(xi+1,zi));
  float c=fr01(hash2(xi,zi+1)), d=fr01(hash2(xi+1,zi+1));
  return (a*(1-xf)+b*xf)*(1-zf) + (c*(1-xf)+d*xf)*zf;
}
static float fbm2(float x,float z){
  return (vnoise2(x,z)*0.55f + vnoise2(x*2.1f,z*2.1f)*0.28f
          + vnoise2(x*4.3f,z*4.3f)*0.17f);
}
static float vnoise3(float x,float y,float z){
  int xi=fl(x),yi=fl(y),zi=fl(z);
  float xf=x-xi, yf=y-yi, zf=z-zi;
  xf=xf*xf*(3-2*xf); yf=yf*yf*(3-2*yf); zf=zf*zf*(3-2*zf);
  float c00=fr01(hash3(xi,yi,zi)), c10=fr01(hash3(xi+1,yi,zi));
  float c01=fr01(hash3(xi,yi,zi+1)), c11=fr01(hash3(xi+1,yi,zi+1));
  float c20=fr01(hash3(xi,yi+1,zi)), c30=fr01(hash3(xi+1,yi+1,zi));
  float c21=fr01(hash3(xi,yi+1,zi+1)), c31=fr01(hash3(xi+1,yi+1,zi+1));
  float a=c00*(1-xf)+c10*xf, b=c01*(1-xf)+c11*xf;
  float c=c20*(1-xf)+c30*xf, d=c21*(1-xf)+c31*xf;
  return (a*(1-yf)+c*yf)*(1-zf) + (b*(1-yf)+d*yf)*zf;
}
static float fbm3(float x,float y,float z){
  return (vnoise3(x,y,z)*0.6f + vnoise3(x*2.2f,y*2.2f,z*2.2f)*0.4f);
}

// ---------------- генерация мира ----------------
void genTree(int x,int z,int h){
  if (x<2||x>WW-3||z<2||z>WD-3) return;
  int th = 4 + (int)(hash2(x,z)%2);
  for (int y=h+1; y<=h+th; y++) setB(x,y,z,WOOD);
  for (int dx=-2; dx<=2; dx++) for (int dz=-2; dz<=2; dz++)
    for (int dy=th-1; dy<=th+2; dy++){
      if (abs(dx)+abs(dz)+abs(dy-th) > 4) continue;
      int y = h+dy;
      if (getB(x+dx,y,z+dz)==AIR) setB(x+dx,y,z+dz,LEAVES);
    }
}
// домик деревни: пол/крыша из досок, стеклянные окна, факел, сундук с лутом
void buildHouse(int cx,int cz){
  if (cx<5||cx>WW-6||cz<5||cz>WD-6) return;
  int h = 0;
  for (int dx=-3;dx<=3;dx++) for(int dz=-3;dz<=3;dz++){
    int hh=10;
    for(int y=WH-2;y>0;y--){
      uint8_t b=getB(cx+dx,y,cz+dz);
      if(b!=AIR&&b!=WATER&&b!=LEAVES){hh=y;break;}
    }
    if (h==0||hh<h) h=hh;
  }
  if (h<3||h>WH-6) return;
  for (int dx=-3;dx<=3;dx++) for(int dz=-3;dz<=3;dz++)
    for(int y=h;y<h+4;y++) setB(cx+dx,y,cz+dz,AIR); // расчистка внутри
  for (int dx=-3;dx<=3;dx++) for(int dz=-3;dz<=3;dz++){
    setB(cx+dx,h,cz+dz,PLANKS); // пол
    setB(cx+dx,h+3,cz+dz,PLANKS); // крыша
    bool edge = (abs(dx)==3)||(abs(dz)==3);
    bool corner = (abs(dx)==3)&&(abs(dz)==3);
    if (edge && !corner){
      for(int y=h+1;y<h+3;y++) setB(cx+dx,y,cz+dz,PLANKS); // стены
      if (dx==3 && (dz==-1||dz==1)) { // окна
        setB(cx+3,h+1,cz+dz,GLASS); setB(cx+3,h+2,cz+dz,GLASS);
      }
      if (dz==3 && (dx==-1||dx==1)) {
        setB(cx+dx,h+1,cz+3,GLASS); setB(cx+dx,h+2,cz+3,GLASS);
      }
    }
  }
  setB(cx-3,h+1,cz,AIR); setB(cx-3,h+2,cz,AIR); // дверь
  setB(cx-1,h+1,cz-1,TORCH);
  setB(cx+2,h+1,cz+2,CHEST); // сундук
}
void genWorld(uint32_t seed){
  w.seed = seed;
  for (int i=0;i<WW*WD*WH;i++) world[i]=AIR;
  static int hmap[WW*WD];
  for (int z=0;z<WD;z++) for (int x=0;x<WW;x++){
    float n = fbm2(x*0.06f, z*0.06f);
    int h = 8 + (int)(n*16.0f);
    if (h>WH-8) h=WH-8; if (h<4) h=4;
    hmap[z*WW+x]=h;
    for (int y=0;y<=h;y++){
      uint8_t b = STONE;
      if (y==h) b = (h<SEA+1)? SAND : GRASS;
      else if (y>=h-3) b = DIRT;
      if (y==0) b = BEDROCK;
      uint32_t r = hash3(x,y,z)%10000;
      if (b==STONE){ // руды тем глубже, чем ценнее
        if (r<55) b=COAL_O;
        else if (r<85 && y<22) b=IRON_O;
        else if (r<97 && y<13) b=GOLD_O;
        else if (r<100 && y<9) b=DIAM_O;
      }
      setB(x,y,z,b);
    }
    if (h<SEA) for (int y=h+1;y<=SEA;y++) setB(x,y,z,WATER); // озёра
  }
  // пещеры
  for (int z=2;z<WD-2;z++) for (int x=2;x<WW-2;x++){
    int h=hmap[z*WW+x];
    for (int y=2;y<h-2;y++){
      if (getB(x,y,z)==AIR) continue;
      if (fbm3(x*0.12f, y*0.16f, z*0.12f) > 0.62f) setB(x,y,z,AIR);
    }
  }
  // деревья на траве
  for (int z=2;z<WD-2;z++) for (int x=2;x<WW-2;x++){
    int h=hmap[z*WW+x];
    if (getB(x,h,z)==GRASS && (int)(hash2(x,z)%100)<3) genTree(x,z,h);
  }
  // деревни: сетка 32x32, шанс 40%
  for (int vi=0;vi<2;vi++) for (int vj=0;vj<2;vj++){
    int cx = vi*32+8 + (int)(hash2(vi*77,vj*99)%16);
    int cz = vj*32+8 + (int)(hash2(vj*13,vi*51)%16);
    if ((int)(hash2(cx*7,cz*11)%100)<40){
      buildHouse(cx,cz);
      buildHouse(cx+6,cz+5);
      int h=0; for(int y=WH-2;y>0;y--){ if(getB(cx,y,cz)!=AIR){h=y;break;} }
      setB(cx,h+1,cz,TORCH); // фонарь посреди деревни
    }
  }
}

// ---------------- инвентарь ----------------
void addItem(int id,int cnt){
  if (id<=0||cnt<=0) return;
  for (int i=0;i<NSL;i++)
    if (inv[i].cnt>0 && inv[i].id==id && inv[i].cnt<250){
      int free_ = 250-inv[i].cnt; int take = cnt<free_?cnt:free_;
      inv[i].cnt+=take; cnt-=take; if (cnt<=0) return;
    }
  for (int i=0;i<NSL;i++)
    if (inv[i].cnt==0){ inv[i].id=(uint8_t)id; inv[i].cnt=(uint8_t)cnt; return; }
}
int countItem(int id){
  int c=0;
  for(int i=0;i<NSL;i++) if(inv[i].cnt>0&&inv[i].id==id) c+=inv[i].cnt;
  return c;
}
bool removeItem(int id,int cnt){
  if (countItem(id)<cnt) return false;
  for (int i=0;i<NSL&&cnt>0;i++)
    if (inv[i].cnt>0&&inv[i].id==id){
      int t = inv[i].cnt<cnt?inv[i].cnt:cnt;
      inv[i].cnt-=t; cnt-=t;
    }
  return true;
}

struct Recipe { uint8_t out,outN,r1,n1,r2,n2; };
static const Recipe recipes[] = {
  {PLANKS,4, WOOD,1, 0,0}, // 4 доски из 1 дерева
  {I_STICK,4, PLANKS,2, 0,0}, // 4 палки из 2 досок
  {TORCH,4, I_COAL,1, I_STICK,1}, // факелы
  {I_WPICK,1, PLANKS,3, I_STICK,2}, // деревянная кирка
  {I_SPICK,1, COBBLE,3, I_STICK,2}, // каменная
  {I_IPICK,1, I_IRON,3, I_STICK,2}, // железная
  {I_DPICK,1, I_DIAM,3, I_STICK,2}, // алмазная
  {I_SWORD,1, COBBLE,2, I_STICK,1}, // меч
  {GLASS,4, SAND,4, 0,0}, // стекло из песка
  {I_IRON,1, IRON_O,1, 0,0}, // переплавка (упрощённо)
  {I_GOLD,1, GOLD_O,1, 0,0},
  {CHEST,1, PLANKS,8, 0,0},
};
static const int NREC = sizeof(recipes)/sizeof(recipes[0]);

// ---------------- физика ----------------
static bool solid(float x,float y,float z){
  uint8_t b = getB(fl(x),fl(y),fl(z));
  return b!=AIR && b!=WATER && b!=TORCH;
}
static bool boxHits(float x,float y,float z){
  for (int dx=-1;dx<=1;dx++) for(int dz=-1;dz<=1;dz++) for(int dy=0;dy<2;dy++){
    if (solid(x+dx*0.3f, y+dy*1.1f, z+dz*0.3f)) return true;
  }
  return false;
}

// ---------------- луч для прицела ----------------
bool rayBlock(float ox,float oy,float oz,float dx,float dy,float dz,
              int* bx,int* by,int* bz,int* fx,int* fy,int* fz,float maxD){
  float x=ox, y=oy, z=oz;
  int ix=fl(x), iy=fl(y), iz=fl(z);
  int sx=dx>0?1:-1, sy=dy>0?1:-1, sz=dz>0?1:-1;
  float tdx = fabsf(dx)>1e-6f? fabsf(1.0f/dx):1e9f;
  float tdy = fabsf(dy)>1e-6f? fabsf(1.0f/dy):1e9f;
  float tdz = fabsf(dz)>1e-6f? fabsf(1.0f/dz):1e9f;
  float tx = fabsf(dx)>1e-6f? (sx>0?(ix+1-x):(x-ix))*tdx : 1e9f;
  float ty = fabsf(dy)>1e-6f? (sy>0?(iy+1-y):(y-iy))*tdy : 1e9f;
  float tz = fabsf(dz)>1e-6f? (sz>0?(iz+1-z):(z-iz))*tdz : 1e9f;
  *fx=0;*fy=0;*fz=0;
  for (int i=0;i<160;i++){
    if (tx<ty && tx<tz){ if(tx>maxD) return false; ix+=sx; tx+=tdx; *fx=-sx;*fy=0;*fz=0; }
    else if (ty<tz){ if(ty>maxD) return false; iy+=sy; ty+=tdy; *fx=0;*fy=-sy;*fz=0; }
    else { if(tz>maxD) return false; iz+=sz; tz+=tdz; *fx=0;*fy=0;*fz=-sz; }
    uint8_t b = getB(ix,iy,iz);
    if (b!=AIR && b!=WATER){ *bx=ix;*by=iy;*bz=iz; return true; }
  }
  return false;
}

// ---------------- рендер ----------------
float firstD[240]; // глубина ближайшей геометрии в каждом столбце

static inline int yOf(float z,float eyeZ,int horizon,float d){
  return horizon - (int)((z-eyeZ)*KPROJ/d);
}

void drawMobSpr(float wx,float wy,float wz,uint16_t body,uint16_t head,
                float scale,float hgt){
  float relx=wx-w.px, rely=wz-w.pz;
  float dist = sqrtf(relx*relx+rely*rely);
  if (dist<0.4f||dist>28) return;
  float da = atan2f(rely,relx) - w.yaw;
  while (da> M_PI) da-=2*M_PI;
  while (da<-M_PI) da+=2*M_PI;
  if (fabsf(da)>0.60f) return; // за краем экрана
  float cxs = 120.0f + (da/0.55f)*120.0f;
  int hpx = (int)(hgt*KPROJ/dist*scale);
  if (hpx<2) return;
  int wpx = hpx*2/5; if (wpx<1) wpx=1;
  int baseY = yOf(wy+hgt*0.5f, w.py+1.6f, 67+(int)w.pitch, dist);
  int top = baseY - hpx/2, bot = baseY + hpx/2;
  int x0 = (int)(cxs - wpx/2), x1 = x0 + wpx;
  if (x1<0||x0>239) return;
  if (x0<0)x0=0; if (x1>239)x1=239;
  int headH = hpx/4;
  for (int x=x0;x<=x1;x++){
    if (dist >= firstD[x]) continue; // спрятан за стеной
    for (int y=top;y<bot;y++){
      if (y<0||y>134) continue;
      fb[y*240+x] = (y < top+headH)? head : body;
    }
  }
}

void renderWorld(){
  float eyeZ = w.py + 1.6f;
  int horizon = 67 + (int)w.pitch;
  float slope = w.pitch / 110.0f;
  uint16_t skyT = mixc(0x0842, 0x2E9E, dayF); // небо: тёмное ночью
  uint16_t skyB = mixc(0x1042, 0x6DBE, dayF);
  for (int y=0;y<135;y++){
    uint16_t c = (y<horizon)? skyT : skyB;
    uint16_t* row = fb + y*240;
    for (int x=0;x<240;x++) row[x]=c;
  }
  for (int i=0;i<240;i++) firstD[i]=1e9f;

  // если голова под водой — синий оверлей и выход
  if (getB(fl(w.px),fl(eyeZ),fl(w.pz))==WATER){
    for (int y=0;y<135;y++){ uint16_t* row=fb+y*240;
      for (int x=0;x<240;x++) row[x]=dimc(0x1AC8,0.8f); }
    return;
  }

  // рейкаст по столбцам (2 пикселя на столбец ради скорости)
  for (int col=0; col<120; col++){
    int sx = col*2;
    float ang = w.yaw + (sx-120)*(0.55f/120.0f);
    float dx=cosf(ang), dy=sinf(ang), dz=slope;
    float L = sqrtf(dx*dx+dy*dy+dz*dz); dx/=L; dy/=L; dz/=L;
    int ix=fl(w.px), iy=fl(eyeZ), iz=fl(w.pz);
    int stx=dx>0?1:-1, sty=dz>0?1:-1, stz=dy>0?1:-1;
    float tdx=fabsf(dx)>1e-6f?fabsf(1/dx):1e9f;
    float tdy=fabsf(dz)>1e-6f?fabsf(1/dz):1e9f;
    float tdz=fabsf(dy)>1e-6f?fabsf(1/dy):1e9f;
    float tx=fabsf(dx)>1e-6f?(stx>0?(ix+1-w.px):(w.px-ix))*tdx:1e9f;
    float ty=fabsf(dz)>1e-6f?(sty>0?(iy+1-eyeZ):(eyeZ-iy))*tdy:1e9f;
    float tz=fabsf(dy)>1e-6f?(stz>0?(iz+1-w.pz):(w.pz-iz))*tdz:1e9f;
    int clipTop = 0;
    int lastAxis = -1;
    for (int it=0; it<200 && clipTop<135; it++){
      float t; int ax;
      if (tx<ty && tx<tz){ t=tx; tx+=tdx; ix+=stx; ax=0; }
      else if (ty<tz){ t=ty; ty+=tdy; iy+=sty; ax=1; }
      else { t=tz; tz+=tdz; iz+=stz; ax=2; }
      if (t>MAXDIST) break;
      lastAxis = ax;
      uint8_t b = getB(ix,iy,iz);
      if (b==AIR) continue;
      float d = t; if (d<0.05f) d=0.05f;
      if (firstD[sx]>1e8f){ firstD[sx]=d; firstD[sx+1]=d; }
      float y1 = yOf(iy+1,eyeZ,horizon,d);
      float y2 = yOf(iy, eyeZ,horizon,d);
      int top = (int)y1, bot=(int)y2;
      if (top<0) top=0;
      if (bot>134) bot=134;
      uint16_t c;
      if (b==WATER) c = dimc(0x1AC8, iy<SEA?1.0f:0.85f);
      else if (lastAxis==1 && dz<0) c = colTop[b]; // верхняя грань
      else c = dimc(colSide[b], (lastAxis==0)?0.72f:0.88f);
      for (int y=top;y<=bot;y++){
        if (y<clipTop) continue; // не закрывать ближние блоки
        fb[y*240+sx]=c; fb[y*240+sx+1]=c;
      }
      if (bot+1>clipTop) clipTop = bot+1;
    }
  }

  // мобы
  for (int i=0;i<mobCount;i++){
    if (!mobs[i].alive) continue;
    uint16_t body=0,head=0; float hgt=1.7f;
    switch (mobs[i].type){
      case 0: body=dimc(0x3BA7,0.9f); head=0x3BA7; break; // зомби
      case 1: body=0xEF7D; head=0xFFFE; break; // скелет
      case 2: body=0x4588; head=0x4588; break; // крипер
      case 3: body=0x51C4; head=0x51C4; break; // корова
      case 4: body=0xE472; head=0xE472; break; // свинья
      case 5: body=0xE71C; head=0x9C29; break; // овца
      case 6: body=0xFFFE; head=0xFFFE; hgt=0.6f; break; // курица
    }
    drawMobSpr(mobs[i].x, mobs[i].y, mobs[i].z, body, head, 1.0f, hgt);
  }
  // стрелы
  for (int i=0;i<8;i++) if (arrows[i].alive)
    drawMobSpr(arrows[i].x,arrows[i].y,arrows[i].z, 0xFFFE,0xFFFE, 0.2f, 0.3f);

  // красная вспышка при уроне
  if (dmgFlash>0){
    for (int y=0;y<135;y++){ uint16_t* row=fb+y*240;
      for (int x=0;x<240;x++) row[x]=mixc(row[x], 0xF800, 0.25f*dmgFlash); }
  }
}

// ---------------- HUD ----------------
void drawHeartRow(int x,int y,int hp,int maxHp){
  for (int i=0;i<maxHp/2;i++){
    int hh = hp - i*2;
    M5Cardputer.Display.fillRect(x+i*8, y, 7, 7, 0x3000); // пустое
    if (hh >= 2) M5Cardputer.Display.fillRect(x+i*8, y, 7, 7, 0xF800); // полное
    else if (hh == 1) M5Cardputer.Display.fillRect(x+i*8, y, 4, 7, 0xF800); // половина
  }
}
void drawHotbar(){
  for (int i=0;i<8;i++){
    int x = OX+4+i*29, y = OY+118;
    M5Cardputer.Display.drawRect(x,y,27,15, i==hotSel?0xFFFF:0x4208);
    if (inv[i].cnt>0){
      M5Cardputer.Display.fillRect(x+2,y+2,23,11,
        isBlockItem(inv[i].id)?colSide[inv[i].id]:0x5ADF);
      M5Cardputer.Display.setTextColor(0x0000,0x0000);
      M5Cardputer.Display.setCursor(x+2,y+3);
      M5Cardputer.Display.print(itemName(inv[i].id)[0]);
      M5Cardputer.Display.setCursor(x+16,y+8);
      M5Cardputer.Display.print(inv[i].cnt);
    }
  }
}
void drawHud(){
  M5Cardputer.Display.setTextColor(0xFFFF,0x0000);
  M5Cardputer.Display.setTextSize(1);
  drawHeartRow(OX+4,OY+4, w.hp, 20);
  drawHotbar();
  M5Cardputer.Display.fillRect(OX+118,OY+66,3,3, 0xFFFF); // прицел
  if (mineProg>0){ // полоска добычи
    M5Cardputer.Display.fillRect(OX+100,OY+78,40,4,0x0000);
    M5Cardputer.Display.fillRect(OX+100,OY+78,(int)(40*mineProg),4,0x07E0);
  }
  if (dayF<0.35f){
    M5Cardputer.Display.setTextColor(0xFFFF,0x0000);
    M5Cardputer.Display.setCursor(OX+200,OY+4);
    M5Cardputer.Display.print("NIGHT");
  }
}

// ---------------- экран крафта ----------------
void drawCraft(){
  M5Cardputer.Display.fillScre
