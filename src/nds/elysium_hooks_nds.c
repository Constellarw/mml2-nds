/* Elysium PC-only hook stubs + PS1 BIOS/libapi shims for MML2-NDS.
 * Returning 0 from Draw*UI / RunOptionsPage lets MML2 render its original PS1 screens. */
#include <stdint.h>
#include <stddef.h>

/* ---- Global flags expected by Elysium game code ---- */
int g_fixOriginalBugs = 1;

int FixingOriginalBugs(void) { return g_fixOriginalBugs; }

/* ---- PS1 BIOS / libapi / libetc stubs ---- */
long DisableEvent(unsigned long e) { (void)e; return 1; }
long ExitCriticalSection(void) { return 0; }
void EnterGameCriticalSection(void) {}
void ResetCallback(void) {}
void StopCallback(void) {}
long StopRCnt(unsigned long spec) { (void)spec; return 1; }

/* ---- Elysium UI override hooks (return 0 = use original PS1 drawing, -1 = no mouse hover) ---- */
int RunOptionsPage(void *menu) { (void)menu; return 0; }
void UseGameOptions(void) {}
int DrawTitleUI(const void *t, int p) { (void)t; (void)p; return 0; }
int TitleUIPointedChoice(int c) { (void)c; return -1; }
int DrawChoicesUI(const void *l, int p, const void *ch, int n, int lv, int a) {
    (void)l;(void)p;(void)ch;(void)n;(void)lv;(void)a; return 0;
}
int DrawSubScreenTabsUI(const void *m) { (void)m; return 0; }
int SubScreenGridTile(int c, int r, int t) { (void)c;(void)r; return t; }
int DrawItemListUI(const void *m, uint32_t f) { (void)m;(void)f; return 0; }
int DrawPartsListUI(const void *m, int a, int b) { (void)m;(void)a;(void)b; return 0; }
int DrawCurrentEquipmentUI(const void *m) { (void)m; return 0; }
int DrawSubScreenBarUI(const void *m) { (void)m; return 0; }
int DrawSubScreenStatusUI(const void *m) { (void)m; return 0; }
int DrawSubScreenTitleUI(const void *m) { (void)m; return 0; }
int DrawMapFloorLabelsUI(const void *m) { (void)m; return 0; }
int DrawMessageBoxWindowUI(const void *m) { (void)m; return 0; }
int DrawMessageBoxArrowUI(const void *m) { (void)m; return 0; }
int DrawMessageBoxHandUI(const void *m) { (void)m; return 0; }
int DrawBevelBoxUI(int a, int b, int c, int d, int e) { (void)a;(void)b;(void)c;(void)d;(void)e; return 0; }
int DrawDiaryListUI(const void *m) { (void)m; return 0; }
int DrawGaugeUI(const void *m) { (void)m; return 0; }
int DrawLeavingGaugeUI(const void *m) { (void)m; return 0; }
int DrawListRowsUI(const void *m) { (void)m; return 0; }
int DrawMinimapArrowUI(const void *m) { (void)m; return 0; }
int DrawMissionBannerUI(const void *m) { (void)m; return 0; }
int DrawRaceCountdownUI(const void *m) { (void)m; return 0; }
int DrawRaceSpeedUI(const void *m) { (void)m; return 0; }
int DrawRatingBarsUI(const void *m) { (void)m; return 0; }
int DrawRepairCounterUI(const void *m) { (void)m; return 0; }
int DrawScreenFadeUI(const void *m) { (void)m; return 0; }
int DrawScreenTintUI(const void *m) { (void)m; return 0; }
int DrawShopListUI(const void *m) { (void)m; return 0; }
int SubScreenUIListScroll(void) { return 0; }
int SubScreenUIMapDrag(int *dx, int *dy) { (void)dx;(void)dy; return 0; }
int SubScreenUIPointedChoice(int c) { (void)c; return -1; }
int SubScreenUIPointedItem(int *r, int *c) { (void)r; (void)c; return 0; }
int MessageBoxClicks(void) { return 0; }
int MessageBoxPointedChoice(const void *w, int c) { (void)w; return c; }
void MessageBoxJumped(void) {}
void MessageBoxesJumped(void) {}
int MessageTypingRests(const void *box) { (void)box; return 0; }
void BeginMessageBoxText(void) {}
void EndMessageBoxText(void) {}
int AddMessageLetter(uint32_t g, const uint8_t *t, int a, uint8_t l) { (void)g;(void)t;(void)a;(void)l; return 0; }
int AddMessageReading(uint32_t g, uint32_t i, uint8_t l) { (void)g;(void)i;(void)l; return 0; }
void SetMessageTextAlignment(int a) { (void)a; }
void EndScrollSlide(void) {}
void BeginScreenSide(int s) { (void)s; }
void EndScreenSide(void) {}
void BeginScreenOverlay(int s) { (void)s; }
void EndScreenOverlay(void) {}
void BeginMinimapMotion(void) {}
void EndMinimapMotion(void) {}
void BeginMinimapPart(int p) { (void)p; }
void EndMinimapPart(void) {}
void MinimapScroll(int x, int y) { (void)x;(void)y; }
void HookPlacesLeftBeforeWarp(void) {}
void ClearPlaceLeftBeforeWarp(void *e) { (void)e; }
int HookCornerPart(void) { return 0; }
void HookCornersMadeBetween(void) {}
void HookCornersMadeBetweenParts(void) {}
void HookCornersMadeFrom(void) {}
void HookCornersMadeOnScreen(void) {}
void HookDecalPacket(void) {}
void HookFixedOnScreen(void) {}
void HookModelPackets(void) {}
void HookPlatform(void) {}
void HookScreenPoint(void) {}
void HookScreenPointMadeFrom(void) {}
void HookScreenPointMoved(void) {}
void HookShadowCaster(void) {}
void HookShadowPacket(void) {}
int HookShadowTooHigh(void) { return 0; }
int UnderwaterFrameTicks(void) { return 0; }

/* ---- Extra Elysium / PsyQ stubs ---- */
extern int LoadImage(void *r, unsigned long *p);
extern int StoreImage(void *r, unsigned long *p);
extern int MoveImage(void *r, int x, int y);
extern void nds_pad_poll(void);
extern int ReadSaveFileBytes(int slot, void *dest, uint32_t offset, uint32_t size);
int LoadImage2(void *r, unsigned long *p) { return LoadImage(r, p); }
int StoreImage2(void *r, unsigned long *p) { return StoreImage(r, p); }
int MoveImage2(void *r, int x, int y) { return MoveImage(r, x, y); }
void SetDrawMove(void *p, void *r, int x, int y) { (void)p;(void)r;(void)x;(void)y; }
void ReadControllers(void) { nds_pad_poll(); }
void ContinueDoorArrival(void) {}
int ReadSaveSlot(int slot, void *dst, uint32_t sz) { return ReadSaveFileBytes(slot, dst, 0, sz); }
int PointerWheel(void) { return 0; }
void BeginScrollSlide(void) {}
void DrawListScrollBar(void) {}
void BeginShiftedDrawing(void) {}
void EndShiftedDrawing(void) {}
int DrawWipeAreaUI(void) { return 0; }
int DrawWipeBandsUI(void) { return 0; }
int DrawWipeDimUI(void) { return 0; }
int DrawWipeRingUI(void) { return 0; }
void HookFoggedMapPackets(void) {}
void SDL_Log(const char *fmt, ...) { (void)fmt; }
uint32_t StoredScreenPoint(const void *src) { return src ? *(const uint32_t *)src : 0u; }
/* StoreSoundSamples(uint32_t address, const void *samples, uint32_t bytes) is implemented in spu_nds.c */
void MixerMuffleVoice(void) {}
void MixerNote(void) {}
void MixerReleaseSpareVoice(void) {}
int MixerSampleRepeats(void) { return 0; }
void MixerStartSpareVoice(void) {}
void MixerStopSpareVoice(void) {}
void MixerTuneSpareVoice(void) {}
int MixerVoiceLevel(void) { return 0; }
int MixerVoiceSounding(void) { return 0; }

/* ---- All Elysium Frame Interpolation (FI*) no-op stubs ---- */
void AddFIBlastRingSegment(void) {}
void AddFIChargeArcBolt(void) {}
void AddFIEffectItem(void) {}
void AddFIHitSparkRay(void) {}
void AddFIModelPart(void) {}
void AddFIPulsingShape(void) {}
void AddFIRayBurstRay(void) {}
void AddFISprayStreak(void) {}
void AddFIStatusTrailPoint(void) {}
void AddFIWeatherParticle(void) {}
void BeginFIBackgroundLayer(void) {}
void BeginFIBlackHole(void) {}
void BeginFIBladeArmBeam(void) {}
void BeginFIBlastRing(void) {}
void BeginFIChargeArcs(void) {}
void BeginFICrusherRings(void) {}
void BeginFIDrillSpin(void) {}
void BeginFIEffectPass(void) {}
void BeginFIGradient(void) {}
void BeginFIGroundShockwave(void) {}
void BeginFIHitSparks(void) {}
void BeginFILaserBeam(void) {}
void BeginFIMapPiece(void) {}
void BeginFIMapTile(void) {}
void BeginFIObjectTurn(void) {}
void BeginFIPulsingShapes(void) {}
void BeginFIRainbow(void) {}
void BeginFIRayBurst(void) {}
void BeginFIRibbonTrail(void) {}
void BeginFIRingColumn(void) {}
void BeginFIRipple(void) {}
void BeginFIScrollingBackground(void) {}
void BeginFISeraLaserBeam(void) {}
void BeginFIShield(void) {}
void BeginFISnowstorm(void) {}
void BeginFISpinningWipe(void) {}
void BeginFISpray(void) {}
void BeginFIStarFlash(void) {}
void BeginFIStatusTrail(void) {}
void BeginFIStormBand(void) {}
void BeginFITeleportLight(void) {}
void BeginFITongue(void) {}
void BeginFIWeather(void) {}
void BeginFIWorldMap(void) {}
void EndFIBackgroundLayer(void) {}
void EndFIBlackHole(void) {}
void EndFIBladeArmBeam(void) {}
void EndFIBlastRing(void) {}
void EndFIChargeArcs(void) {}
void EndFICrusherRings(void) {}
void EndFIDrillSpin(void) {}
void EndFIEffectPass(void) {}
void EndFIGradient(void) {}
void EndFIGroundShockwave(void) {}
void EndFIHitSparks(void) {}
void EndFILaserBeam(void) {}
void EndFIMapItem(void) {}
void EndFIObjectTurn(void) {}
void EndFIPulsingShapes(void) {}
void EndFIRainbow(void) {}
void EndFIRayBurst(void) {}
void EndFIRibbonTrail(void) {}
void EndFIRingColumn(void) {}
void EndFIRipple(void) {}
void EndFIScrollingBackground(void) {}
void EndFISeraLaserBeam(void) {}
void EndFIShield(void) {}
void EndFISnowstorm(void) {}
void EndFISpinningWipe(void) {}
void EndFISpray(void) {}
void EndFIStarFlash(void) {}
void EndFIStatusTrail(void) {}
void EndFIStormBand(void) {}
void EndFITeleportLight(void) {}
void EndFITongue(void) {}
void EndFIWeather(void) {}
void EndFIWorldMap(void) {}
void FIAreaShift(void) {}
void FICameraCut(void) {}
void FICameraShake(void) {}
void FICameraUpdate(void) {}
void FIChargeArcsBall(void) {}
void FIEffectColorsJumped(void) {}
void FIEffectPlace(void) {}
void FIEffectPlacePair(void) {}
void FIEffectSizeJumped(void) {}
void FIEffectsCarried(void) {}
void FIGlowTrail(void) {}
void FILockOnArrows(void) {}
void FINewestFlash(void) {}
void FIObjectBeingUpdated(void) {}
void FIObjectCarried(void) {}
void FIObjectCreated(void) {}
void FIObjectOnFloor(void) {}
void FIObjectPlaced(void) {}
void FIOrbitCamera(void) {}
void FIPaletteFade(void) {}
void FIPointPiece(void) {}
void FIRotatedCopy(void) {}
void FISceneCamera(void) {}
void FISceneCameraCommand(void) {}
void FISceneCameraExact(void) {}
void FISceneCameraGlide(void) {}
void FIScrolledCopy(void) {}
void FIWeatherParticleStarted(void) {}
uint8_t g_englishVersion = 1;
int g_screenExtraWidth = 0;
int g_mapViewCameraMove = 0;
int g_mapViewEdgeAngle = 0x100;
int g_mapViewMargin256 = 256;
int g_mapViewSlope = 0x6A;
int WidenMapView(int x) { return x; }
void CopyScreenPoint(void *dst, const void *src) { if (dst && src) *(uint32_t *)dst = *(const uint32_t *)src; }
void CopyScreenPoints(void *dst, const void *src, int n) {
    uint32_t *d = (uint32_t *)dst; const uint32_t *s = (const uint32_t *)src;
    if (d && s) for (int i = 0; i < n; i++) d[i] = s[i];
}
int DrawWeaponListUI(void) { return 0; }
int DrawWeaponPreviewUI(void) { return 0; }
int DrawWeaponStatsUI(void) { return 0; }
void *ListPointer(void *p) { return p; }
