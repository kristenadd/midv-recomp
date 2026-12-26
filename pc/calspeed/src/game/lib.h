// What the game's own code calls that was not its own: the C library, the board's drivers, the drawing library. All of it is
// written new here (lib.cpp: memory, text, files, time, coins; gfx.cpp: drawing; snd.cpp: sound).
#pragma once
#include "rt.h"

namespace game {

// any argument: a number, an address, or a float whose bits stand for one
struct W
{
	uint64_t v;
	W() : v(0) {}
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> W(T x) : v(uint64_t(longlong(x))) {}
	W(float x) : v(uint64_t(longlong(bits<int32_t>(x)))) {}
	W(double x) : v(bits<uint64_t>(x)) {}
	W(undefined4 x) : v(uint64_t(longlong(int32_t(x.v)))) {}
	W(undefined8 x) : v(x.v) {}
	W(bitf x) : W(x.f) {}
	W(bitd x) : W(x.f) {}
	W(CodeP x) : v(uint64_t(longlong(int32_t(x.a)))) {}
	template <class T> W(P<T> x) : v(uint64_t(longlong(int32_t(x.a)))) {}
	template <class T> W(biti<T> x) : v(x.v) {}
	int i() const { return int(v); }
	uint32_t u() const { return uint32_t(v); }
	template <class T = char> T *p() const { return reinterpret_cast<T *>(host(uint32_t(v))); }
};
struct FILE { uint32_t handle; };
struct stat_t { uint8_t b[0x40]; };
typedef CodeP __compar_fn_t;

// memory and text
P<void> memset(W d, W c, W n);
P<void> memcpy(W d, W s, W n);
P<void> memmove(W d, W s, W n);
int memcmp(W a, W b, W n);
P<char> strcpy(W d, W s);
P<char> strcat(W d, W s);
P<char> strchr(W s, W c);
P<char> strrchr(W s, W c);
int strcmp(W a, W b);
int strncmp(W a, W b, W n);
uint strlen(W s);
void qsort(W base, W n, W size, CodeP less);
int rand();
void srand(W seed);
int format(char *out, int size, const char *text, const W *arg, int n);
template <class... T> int sprintf(W out, W text, T... t) { const W a[] = { W(t)..., W() }; return format(out.p(), 256, text.p(), a, int(sizeof...(T))); }
void message(int kind, int line, W text, const W *arg, int n);
template <class... T> void TestMessage(W text, T... t) { const W a[] = { W(t)..., W() }; message(0, 0, text, a, int(sizeof...(T))); }
template <class... T> void display(W text, T... t) { const W a[] = { W(t)..., W() }; message(1, 0, text, a, int(sizeof...(T))); }
template <class... T> void InfoMessage(W line, W text, T... t) { const W a[] = { W(t)..., W() }; message(2, line.i(), text, a, int(sizeof...(T))); }
template <class... T> void InfoMessage1(W line, W text, T... t) { const W a[] = { W(t)..., W() }; message(3, line.i(), text, a, int(sizeof...(T))); }
void txt_clr_wid(W x, W y, W n);
void text_at(int x, int y, int colour, W text, const W *arg, int n);
template <class... T> void xyechof(W x, W y, W text, T... t) { const W a[] = { W(t)..., W() }; text_at(x.i(), y.i(), 0, text, a, int(sizeof...(T))); }
template <class... T> void xyechofc(W c, W x, W y, W text, T... t) { const W a[] = { W(t)..., W() }; text_at(x.i(), y.i(), c.i(), text, a, int(sizeof...(T))); }
void sst_text2fb(W);

// sums
float sinf(float x);
float cosf(float x);
inline float atan2f(float a, float b) { return ::atan2f(a, b); }
inline float asinf(float x) { return ::asinf(x); }
// (the board's program was built with double meaning float)
float sin(float x);
float cos(float x);
inline float tan(float x) { return ::tanf(x); }
inline float acos(float x) { return ::acosf(x); }
inline float atan2(float a, float b) { return ::atan2f(a, b); }
inline float exp(float x) { return ::expf(x); }
inline float sqrt(float x) { return ::sqrtf(x); }

// files
P<FILE> fopen(W name, W mode);
int fread(W to, W size, W n, P<FILE> f);
int fclose(P<FILE> f);
int stat(W name, W to);
undefined8 FUN_8002e294(W pattern, W, W found);                      // a folder's files: the first, the next
undefined8 FUN_8002e1ec(W found);
int LoadRawSound(W, W, W name, W, W);
uint fdOpen(W name);
void fdSeek(W f, W at, W from);
void fdClose(W f);
undefined8 fdRead(W f, W to, W n, W then, W arg);
undefined8 fdReadReset(W f, W to, W n, W then, W arg);

// time, controls, coins and what is kept
uint prc_get_count();
uint prc_set_ipl(W level);
void prc_delay(W ticks);
inline void prff_start(W) {}
inline void prff_stop(W) {}
uint ctl_read_sw(W);
uint ctl_read_debug(W);
uint ctl_mod_latch(W);
void lamps(uint32_t on);
void SetForce(W);
uint GetPICDateTime(W to);

void idle();
// Steps the game takes once a picture, made for the board's 30 a second on the road. At 60 there: half as far, or every other time.
bool on_road();
float keep(float k);                                              // x = x * k            -> x = x * keep(k)
float take(float k);                                              // x += (to - x) * k    -> x += (to - x) * take(k)
float part(float d);                                              // x += d               -> x += part(d)
int board_step();                                                 // n = n + 1            -> n = n + board_step()
void FUN_8007c06c(W);
void FUN_8007c158(W);
void FUN_8007cd60(W);
int fdStatus(float f, float = 0, int = 0, int = 0);
void ControlInit();
void PhoenixInit();
void StartMovie(P<char> name);
void FUN_8007b42c(W record, W = 0);
void cn_click_counter(W);
inline void txt_str(W, W, W, W) {}
inline void prc_panic(W, W = 0) {}
inline void __main() {}
inline void ResetTextureDMA(W = 0, W = 0, W = 0, W = 0) {}
int SoundInit();
uint LoadBank(W, W, W name, W size, W);
undefined1 TriggerStream(W volume, W loop);
void FUN_80069d44(longlong, ulonglong, int);

// the link between cabinets: there is one
int NetActive();
undefined4 NetBase();
void ClearRaceTime();
void StartRaceTime();
void UpdateRaceTime1();
inline void UpdateRaceTime() {}
inline undefined4 NetPolePosition() { return 0; }
inline void InitNetPlayers(W, W, W, W) {}
inline void InitNetDrones(W, W) {}
inline ulonglong NetTrack() { return ~0ull; }
inline undefined8 InitNetwork() { G(int, 0x80746370) = 0; return 0; }
inline void FlushNet() {}
inline void NetUpdate() {}
inline void NetDroneUpdate(W) {}
inline undefined4 NetWaiting() { return 0; }
inline void NetFinished() {}
inline void NetDroneFinish(W) {}
inline void NetDroneFree(W) {}
inline void NetLapCheck(W) {}
inline undefined8 NetCheckpoint(longlong crossed, W) { return crossed != 0 ? 1 : 0; }
inline void NetTrash(W, W, W) {}
inline undefined8 NetSync(W, W) { return 1; }
inline int NetSyncAttract(int v) { return v; }
int NetSyncDTS(int v);
inline int NetBusy() { return 0; }
template <class... T> void NetDebug(T...) {}
template <class... T> void NetError(T...) {}
template <class... T> void NetSend(T...) {}
template <class... T> void NetParse(T...) {}
inline int GetId(W) { return -1; }
inline void NetAction() {}

// drawing: the few states the game sets by hand, and corners already on the screen
void grAlphaBlendFunction(W rs, W rd, W as, W ad);
void grAlphaCombine(W fn, W factor, W local, W other, W invert);
void grColorCombine(W fn, W factor, W local, W other, W invert);
void grTexCombine(W, W fn, W factor, W, W, W, W);
inline void grTexCombineFunction(W, W) {}
inline void grAlphaTestFunction(W) {}
void grAlphaTestReferenceValue(W v);
void grConstantColorValue(W c);
void grDepthBufferFunction(W fn);
void grDepthBufferMode(W m);
void grDepthMask(W on);
void grColorMask(W, W);
void grTexClampMode(W, W s, W t);
void grFogTable(W t);
void grFogColorValue(W c);
inline void grFogMode(W) {}
inline void grCullMode(W) {}
inline void grDitherMode(W) {}
inline void grHints(W, W) {}
inline void grTexFilterMode(W, W, W) {}
inline void grTexMipMapMode(W, W, W) {}
void grBufferClear(W colour, W alpha, W depth);
uint grBufferSwap(W interval);
uint grBufferNumPending();
inline void grGlideShutdown() {}
inline uint grSstStatus() { return 0x0ffff03f; }
uint grSstVideoLine();
inline void grSstPerfStats(W) {}
void agcDrawTriangle(W a, W b, W c);
void DrawAlphaFaces();
void grDrawTriangle(W a, W b, W c);
void grDrawPlanarPolygon(W n, W index, W corners);
void grDrawLine(W a, W b);
void grDrawPoint(W a);
void grTexSource(W, W address, W, W info);
void grTexDownloadMipMap(W, W address, W, W info);
void grTexDownloadMipMapLevelPartial(W, W address, W lod, W large, W aspect, W format, W, W data, W start, W end);
inline uint grTexMinAddress(W = 0) { return 0; }
inline uint grTexMaxAddress(W = 0) { return 0x3ffff8; }
uint grTexCalcMemRequired(W small, W large, W aspect, W format);
template <class... T> float guFogTableIndexToW(T...) { return 0.0f; }
template <class... T> void guFogGenerateLinear(T...) {}
void SetTexSource(W texture, W = 0, W = 0, W = 0);
uint gu3dfLoad(W name, W to);

// sound
inline uint adiInit(W, W, W, W) { return 0; }
inline uint adiInterfaceVersion() { return 0x100; }
inline uint adiOSVersion() { return 0x100; }
inline uint adiLockQueue() { return 0; }
inline uint adiUnlockQueue() { return 0; }
uint adiPoll();
uint adiPlaySound(W n, W volume, W pan, W priority);
uint adiPlayReservedSound(W n, W volume, W pan, W priority, W voice = 0);
uint adiReserveTrack(W);
uint adiSetSoundVolume(W n, W volume);
uint adiSetStreamVolume(W volume);
uint adiStartStream(W a, W na, W b, W nb, W then);
uint adiStreamBlock(W s, W at, W n);
uint adiStopStream(W s = 0);
uint adiStopSound(W n);
uint adiStopTrack(W n);
uint adiStopAllSounds();
uint adiUpdatePlayerEngine(W volume, W pan, W rpm, W = 0);
uint adiUpdateDroneEngine(W n, W volume, W pan, W rpm);
void aud_dyn_adjvol(W which);
int aud_bank_cmd_size(W);
int aud_bank_data_size(W);
inline uint soundHardwareReset() { return 1; }
inline uint soundGetAsicRev(W) { return 0; }
inline uint soundGetEppromRev(W) { return 0; }
uint soundPutWord(W);
uint soundGetWord(W to);

int get_lap_count(W track);
int test_track();
inline uint CONCAT11(W h, W l) { return (h.u() & 0xff) << 8 | (l.u() & 0xff); }
inline W SUB42(W v, W at) { return W(uint16_t(v.u() >> (at.i() * 8))); }

}   // namespace game
