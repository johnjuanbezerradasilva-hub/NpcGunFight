#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>
#include <math.h>

MYMODCFG(local.tacticalgunfight, TacticalGunfight, 1.0, user)

#define MAX_SHOOTERS   16
#define MOVE_CD_MS     2600
#define COVER_CD_MS    4800
#define DUCK_CD_MS     5500
#define DUCK_CHANCE    70

struct CVector { float x, y, z; };
typedef uint8_t (*Bool1_t)(void*);
typedef int     (*GetRef_t)(void*);
typedef void*   (*GetTaskSec_t)(void*, int);
typedef void    (*SetTaskSec_t)(void*, void*, int);
typedef void    (*SetTask_t)(void*, void*, int, bool);
typedef void*   (*TaskNew_t)(unsigned);
typedef void*   (*DuckC_t)(void*, uint8_t, uint16_t, int16_t);
typedef void*   (*GoToShootC_t)(void*, int, const CVector*, void*, CVector, float, float);
typedef void*   (*FindCover_t)(void*, CVector*, bool);
typedef void    (*FindCoverPos_t)(void*, void*, CVector*, CVector*);

static Bool1_t IsAlive, CanPedDuck;
static GetRef_t GetPedRef;
static GetTaskSec_t GetTaskSecondary;
static SetTaskSec_t SetTaskSecondary;
static SetTask_t SetTask;
static TaskNew_t TaskNew;
static DuckC_t DuckC;
static GoToShootC_t GoToShootC;
static FindCover_t FindAndReserveCover;
static FindCoverPos_t FindCoordsCover;
static uint32_t* g_timeMs = nullptr;

static void* g_lastPlayer = nullptr;
static uint32_t g_prevTime = 0;

struct Shooter {
    int ref;
    uint32_t lastMove, lastCover, lastDuck;
};
static Shooter g_sh[MAX_SHOOTERS];

static void GetPos(void* e, CVector* o) {
    uint8_t* m = *(uint8_t**)((uint8_t*)e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)((uint8_t*)e + 4);
    o->x = p[0]; o->y = p[1]; o->z = p[2];
}
static inline uint8_t* Veh(void* p) { return *(uint8_t**)((uint8_t*)p + 0x590); }
static inline uint8_t* Intel(void* p) { return *(uint8_t**)((uint8_t*)p + 0x440); }

static Shooter* GetShooter(void* ped, uint32_t now) {
    int ref = GetPedRef(ped);
    Shooter* oldest = &g_sh[0];
    for(int i = 0; i < MAX_SHOOTERS; ++i) {
        if(g_sh[i].ref == ref) return &g_sh[i];
        if(!g_sh[i].ref) { oldest = &g_sh[i]; break; }
        if(g_sh[i].lastMove < oldest->lastMove) oldest = &g_sh[i];
    }
    oldest->ref = ref;
    oldest->lastMove = now - 1500;
    oldest->lastCover = 0;
    oldest->lastDuck = 0;
    return oldest;
}

DECL_HOOKv(KillArmed_ControlSubTask, void* self, void* ped)
{
    KillArmed_ControlSubTask(self, ped);

    if(!g_lastPlayer || !ped || ped == g_lastPlayer || !IsAlive(ped) || Veh(ped)) return;
    void* target = *(void**)((uint8_t*)self + 0x10);
    if(!target || !IsAlive(target)) return;

    uint8_t* intel = Intel(ped);
    if(!intel) return;
    void* taskMgr = intel + 4;

    uint32_t now = *g_timeMs;
    Shooter* s = GetShooter(ped, now);
    uint32_t roll = (now ^ (uint32_t)s->ref) % 100;

    // 1) Atirar agachado (slot secundario 2 = TASK_SECONDARY_DUCK)
    if(now - s->lastDuck >= DUCK_CD_MS) {
        s->lastDuck = now;
        if(!GetTaskSecondary(taskMgr, 2) && CanPedDuck(ped) && (int)roll < DUCK_CHANCE) {
            void* dt = TaskNew(0x80);
            if(dt) {
                DuckC(dt, 1, 4500, -1);
                SetTaskSecondary(taskMgr, dt, 2);
            }
        }
    }

    // 2) Pegar cobertura (paredes, carros, objetos) ou mover atirando
    if(now - s->lastMove < MOVE_CD_MS) return;

    CVector pPos, tPos;
    GetPos(ped, &pPos);
    GetPos(target, &tPos);

    float dx = tPos.x - pPos.x, dy = tPos.y - pPos.y;
    float dist = sqrtf(dx*dx + dy*dy);
    if(dist < 2.0f || dist > 65.0f) return;

    CVector moveDst = pPos;
    bool haveDst = false;
    int moveState = 6; // PEDMOVE_RUN

    if(now - s->lastCover >= COVER_CD_MS) {
        s->lastCover = now;
        void* cp = FindAndReserveCover(ped, &tPos, false);
        if(cp) {
            FindCoordsCover(cp, ped, &tPos, &moveDst);
            haveDst = true;
        }
    }

    if(!haveDst) {
        // Strafe tatico: anda/corre lateralmente enquanto atira, sem ficar parado
        float nx = dx / dist, ny = dy / dist;
        float side = ((now ^ (uint32_t)s->ref) & 1) ? 1.0f : -1.0f;
        float step = 5.5f;
        moveDst.x = pPos.x + (-ny * side * step) + (nx * ((dist > 18.0f) ? 2.5f : -1.5f));
        moveDst.y = pPos.y + ( nx * side * step) + (ny * ((dist > 18.0f) ? 2.5f : -1.5f));
        moveDst.z = pPos.z;
        moveState = (dist > 22.0f) ? 6 : 4; // corre longe, anda atirando de perto
        haveDst = true;
    }

    if(haveDst) {
        void* gt = TaskNew(0x90);
        if(gt) {
            GoToShootC(gt, moveState, &moveDst, target, tPos, 1.2f, 0.5f);
            SetTask(taskMgr, gt, 3, false);
            s->lastMove = now;
        }
    }
}

DECL_HOOKv(PlayerPed_ProcessControl, void* self)
{
    PlayerPed_ProcessControl(self);
    uint32_t now = *g_timeMs;
    if(self != g_lastPlayer || now < g_prevTime) {
        g_lastPlayer = self; g_prevTime = now;
        for(int i = 0; i < MAX_SHOOTERS; ++i) g_sh[i].ref = 0;
        return;
    }
    g_prevTime = now;
}

#define SYM(v, t, n) if(!(v = (t)aml->GetSym(h, n))) return
extern "C" void OnModLoad()
{
    void* h = aml->GetLibHandle("libGTASA.so"); if(!h) return;
    SYM(IsAlive, Bool1_t, "_ZNK4CPed7IsAliveEv");
    SYM(CanPedDuck, Bool1_t, "_ZN15CTaskSimpleDuck10CanPedDuckEP4CPed");
    SYM(GetPedRef, GetRef_t, "_ZN6CPools9GetPedRefEP4CPed");
    SYM(GetTaskSecondary, GetTaskSec_t, "_ZNK12CTaskManager16GetTaskSecondaryEi");
    SYM(SetTaskSecondary, SetTaskSec_t, "_ZN12CTaskManager16SetTaskSecondaryEP5CTaski");
    SYM(SetTask, SetTask_t, "_ZN12CTaskManager7SetTaskEP5CTaskib");
    SYM(TaskNew, TaskNew_t, "_ZN5CTasknwEj");
    SYM(DuckC, DuckC_t, "_ZN15CTaskSimpleDuckC1Ehts");
    SYM(GoToShootC, GoToShootC_t, "_ZN29CTaskComplexGoToPointShootingC1EiRK7CVectorP7CEntityS0_ff");
    SYM(FindAndReserveCover, FindCover_t, "_ZN6CCover24FindAndReserveCoverPointEP4CPedR7CVectorb");
    SYM(FindCoordsCover, FindCoverPos_t, "_ZN6CCover25FindCoordinatesCoverPointEP11CCoverPointP4CPedR7CVectorS5_");
    SYM(g_timeMs, uint32_t*, "_ZN6CTimer22m_snTimeInMillisecondsE");

    HOOKSYM(KillArmed_ControlSubTask, h, "_ZN30CTaskComplexKillPedOnFootArmed14ControlSubTaskEP4CPed");
    HOOKSYM(PlayerPed_ProcessControl, h, "_ZN10CPlayerPed14ProcessControlEv");
}
