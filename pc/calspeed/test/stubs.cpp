// Written once by hand and script: what draws or sounds is only noted down.
#include "../src/game/game.h"
#include "test.h"
namespace game {
void grAlphaBlendFunction(W a0, W a1, W a2, W a3) { note("grAlphaBlendFunction", a0, a1, a2, a3); }
void grAlphaCombine(W a0, W a1, W a2, W a3, W a4) { note("grAlphaCombine", a0, a1, a2, a3, a4); }
void grColorCombine(W a0, W a1, W a2, W a3, W a4) { note("grColorCombine", a0, a1, a2, a3, a4); }
void grTexCombine(W a0, W a1, W a2, W a3, W a4, W a5, W a6) { note("grTexCombine", a0, a1, a2, a3, a4, a5, a6); }
void grAlphaTestReferenceValue(W a0) { note("grAlphaTestReferenceValue", a0); }
void grConstantColorValue(W a0) { note("grConstantColorValue", a0); }
void grDepthBufferFunction(W a0) { note("grDepthBufferFunction", a0); }
void grDepthBufferMode(W a0) { note("grDepthBufferMode", a0); }
void grDepthMask(W a0) { note("grDepthMask", a0); }
void grColorMask(W a0, W a1) { note("grColorMask", a0, a1); }
void grTexClampMode(W a0, W a1, W a2) { note("grTexClampMode", a0, a1, a2); }
void grFogTable(W a0) { note("grFogTable", a0); }
void grFogColorValue(W a0) { note("grFogColorValue", a0); }
void grBufferClear(W a0, W a1, W a2) { note("grBufferClear", a0, a1, a2); }
uint grBufferSwap(W a0) { note("grBufferSwap", a0); return 0; }
void grTexSource(W a0, W a1, W a2, W a3) { note("grTexSource", a0, a1, a2, a3); }
void grTexDownloadMipMap(W a0, W a1, W a2, W a3) { note("grTexDownloadMipMap", a0, a1, a2, a3); }
void SetTexSource(W a0, W a1, W a2, W a3) { note("SetTexSource", a0); }
uint adiPlaySound(W a0, W a1, W a2, W a3) { note("adiPlaySound", a0, a1, a2, a3); return 0; }
uint adiPlayReservedSound(W a0, W a1, W a2, W a3, W a4) { note("adiPlayReservedSound", a0, a1, a2, a3, a4); return 0; }
uint adiReserveTrack(W a0) { note("adiReserveTrack", a0); return 0; }
uint adiSetSoundVolume(W a0, W a1) { note("adiSetSoundVolume", a0, a1); return 0; }
uint adiSetStreamVolume(W a0) { note("adiSetStreamVolume", a0); return 0; }
uint adiStopStream(W a0) { note("adiStopStream", a0); return 0; }
uint adiStopSound(W a0) { note("adiStopSound", a0); return 0; }
uint adiStopTrack(W a0) { note("adiStopTrack", a0); return 0; }
uint adiStopAllSounds() { note("adiStopAllSounds"); return 0; }
uint adiUpdatePlayerEngine(W a0, W a1, W a2, W a3) { note("adiUpdatePlayerEngine", a0, a1, a2); return 0; }
uint adiUpdateDroneEngine(W a0, W a1, W a2, W a3) { note("adiUpdateDroneEngine", a0, a1, a2, a3); return 0; }
uint soundPutWord(W a0) { note("soundPutWord", a0); return 0; }
uint soundGetWord(W a0) { note("soundGetWord", a0); return 0; }
uint adiPoll() { note("adiPoll"); return 0; }
uint grBufferNumPending() { note("grBufferNumPending"); return 0; }
uint adiStreamBlock(W a0, W a1, W a2) { note("adiStreamBlock", a0, a1, a2); return 0; }
uint adiStartStream(W a0, W a1, W a2, W a3, W a4) { note("adiStartStream", a0, a1, a2, a3, a4); return 0; }
void agcDrawTriangle(W a0, W a1, W a2) { note_corners("agcDrawTriangle", {a0, a1, a2}); }
void grDrawTriangle(W a0, W a1, W a2) { note_corners("grDrawTriangle", {a0, a1, a2}); }
void grDrawLine(W a0, W a1) { note_corners("grDrawLine", {a0, a1}); }
void grDrawPoint(W a0) { note_corners("grDrawPoint", {a0}); }
void grDrawPlanarPolygon(W n, W index, W c) { for (int i = 0; i < n.i(); i++) note_corners("poly", { W(c.u() + uint32_t(index.p<int>()[i]) * 60) }); }
uint grTexCalcMemRequired(W, W, W, W) { return 0; }
uint gu3dfLoad(W, W) { return 0; }
int aud_bank_cmd_size(W) { return 0; }
int aud_bank_data_size(W) { return 0; }
undefined1 TriggerStream(W, W) { return 0; }
uint LoadBank(W, W, W, W, W) { return 1; }
int SoundInit() { return 1; }
int LoadRawSound(W, W, W, W, W) { return 0; }
void FUN_80069d44(longlong, ulonglong, int) {}
}
