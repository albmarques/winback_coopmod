// Enemy reinforcements (option "reinforcements": Off / Few / Many / Horde).
// Included from coop.c right after enemy_ai.h (section 6).
//
// How the game makes enemies (read from the ROM, see md/COOP_FUNCIONAMENTO.md Passo 73):
//  - Each stage has a list of enemy entries at 0x80158904, 22 bytes each:
//      +0 s16 x, +2 y, +4 z, +6 heading, +8 floor marker (room = func_8003CB80(marker)),
//      +0xA type (index in 0x801BED70, 24 bytes: +0xC model), +0xB life, +0xC group,
//      +0xE..+0x11 behaviour flags (-> enemy +0x1958; 0x20 = scripted), +0x12 drop.
//    The stage's range comes from the 6-byte table at 0x801588E6 (key == S16(0x8016A4EA),
//    then u16 first, u16 count; func_8005208C reads it the same way).
//  - func_8002C86C(entry) builds the whole enemy of that entry in a free character slot
//    (+0x92 == 0) at its own place, and returns 0 when no slot is free. The enemy keeps
//    its entry in +0x176A.
//  - On death (0x8002E3EC) the enemy raises event 7 with its group (+0x1766) through
//    func_8009C2E4, which can run stage scripts (doors, scenes). func_8009C2E4 does nothing
//    while SCRIPT_FLAGS & 2 is set, which the mod uses so a reinforcement's death does not
//    run those scripts again.
// A reinforcement is a new enemy of a random kind used in this stage (model loaded, not a boss,
// not scripted), placed where an enemy already stood in a player's room, out of everyone's sight
// and not too close. It borrows the record of an enemy that is dead now (the game keeps one record
// per enemy), so the stage's own spawns keep their records.

extern int func_8002C86C(int entry);

#define RF_ENTRIES     0x80158904u
#define RF_ENTRY_SZ    22u
#define RF_RANGES      0x801588E6u
#define RF_STAGE_KEY   0x8016A4EAu
#define RF_TYPES       0x801BED70u

//                                      Off  Few   Many  Horde
static const unsigned short rf_every[4] = { 0, 1200, 600,  300 };  // logic frames between tries
static const unsigned char rf_cap[4]    = { 0, 3,    4,    5 };    // living enemies at most
static const unsigned char rf_spare[4]  = { 0, 2,    2,    1 };    // character slots kept free

static unsigned char rf_seen[256];      // entry appeared in this stage
static unsigned int rf_obj[8];          // slot's object when it was made as a reinforcement
static unsigned char rf_idx[8];         // and its entry
static unsigned int rf_timer;
static unsigned int rf_cur;             // enemy being updated (death event comes from its update)
static int rf_blocked;                  // SCRIPT_FLAGS & 2 set by the mod around func_8009C2E4

static int rf_level(void) {
    unsigned int v = recomp_get_config_u32("reinforcements");
    return v > 3 ? 0 : (int)v;
}

static void rf_stage_reset(void) {
    for (int i = 0; i < 256; i++) rf_seen[i] = 0;
    for (int i = 0; i < 8; i++) rf_obj[i] = 0;
    rf_timer = 0;
    rf_cur = 0;
}

// Called at the start of each enemy update.
static void rf_enemy_begin(unsigned int e) {
    rf_cur = e;
    if (e >= 0x80000000u && e < 0x80800000u) rf_seen[U8(e + 0x176A)] = 1;
}

static int rf_is_reinforcement(unsigned int e) {
    int s = ai_slot_index(e);
    if (s < 0) return 0;
    return rf_obj[s] != 0 && rf_obj[s] == U32(e + 0x1740) && rf_idx[s] == U8(e + 0x176A);
}

// func_8009C2E4 begin/end: a reinforcement's death (event 7) does not run the stage's scripts.
static void rf_dispatch_begin(int type) {
    rf_blocked = 0;
    if ((type & 0xFF) == 7 && rf_cur != 0 && rf_is_reinforcement(rf_cur) && !(U16(SCRIPT_FLAGS) & 2)) {
        U16(SCRIPT_FLAGS) |= 2;
        rf_blocked = 1;
        if (recomp_get_config_u32("log") != 0) {
            unsigned int v[2] = { U8(rf_cur + 0x176A), U8(rf_cur + 0x1766) };
            lad_log("rf_death_event_blocked", v, 2);
        }
    }
}

static void rf_dispatch_end(void) {
    if (rf_blocked) {
        U16(SCRIPT_FLAGS) &= (unsigned short)~2u;
        rf_blocked = 0;
    }
}

static int rf_entry_alive(int idx, int first_slot) {
    for (int s = first_slot; s < 8; s++) {
        unsigned int c = CHAR_SLOTS + (unsigned int)s * CHAR_SLOT_SZ;
        if (U16(c + 0x92) != 0 && U8(c + 0x176A) == (unsigned int)idx && S8(c + 0x176B) > 0) return 1;
    }
    return 0;
}

// Is the point (x, y + 150, z) seen from this player's head (bone 8, +0xCD4)?
static int rf_seen_by(unsigned int p, float x, float y, float z) {
    static float from[3], to[3];
    from[0] = F32(p + 0xCD4); from[1] = F32(p + 0xCD8); from[2] = F32(p + 0xCDC);
    to[0] = x; to[1] = y + 150.0f; to[2] = z;
    return func_80044928(U32(p + 0x1740), (unsigned int)from, (unsigned int)to) == 0;
}

// Is this model in the stage's loaded model list (0x8011D4E0, bytes up to 0xFF)? func_800A8B10
// falls back to another model's buffers when it is not, so only loaded models are used.
static int rf_model_loaded(unsigned int model) {
    for (unsigned int a = 0x8011D4E0u; a < 0x8011D4E0u + 64; a++) {
        unsigned int m = U8(a);
        if (m == 0xFF) return 0;
        if (m == model) return 1;
    }
    return 0;
}

// seed -> 0..n-1 without a divide (no trap instruction).
static int rf_pick(unsigned int seed, int n) {
    int v = (int)(seed & 255);
    while (v >= n) v -= n;
    return v;
}

// Once per logic frame (end of func_800944E0).
static void rf_tick(void) {
    for (int s = 0; s < 8; s++) {                  // a freed slot is no longer a reinforcement
        if (rf_obj[s] != 0 && U16(CHAR_SLOTS + (unsigned int)s * CHAR_SLOT_SZ + 0x92) == 0) rf_obj[s] = 0;
    }
    int lv = rf_level();
    if (lv == 0) return;
    if (!(U8(MODE) & 1) || !(U16(STATE) & 1) || (U16(STATE) & 8) || in_cutscene || U8(CUTSCENE_FLAG) != 0) return;
    if (++rf_timer < rf_every[lv]) return;
    rf_timer = rf_every[lv] - 60;       // nothing found: look again in about a second

    int players = U8(PLAYERS) == 2 ? 2 : 1;
    int first_slot = players;           // slots 0 (and 1 in co-op) are the players
    unsigned int pl[2];
    int np = 0;
    for (int k = 0; k < players; k++) {
        unsigned int p = U32(PLAYER_PTRS + (unsigned int)k * 4);
        if (p != 0 && S8(p + 0x176B) > 0) pl[np++] = p;
    }
    if (np == 0) return;

    int alive = 0, free_slots = 0;
    for (int s = first_slot; s < 8; s++) {
        unsigned int c = CHAR_SLOTS + (unsigned int)s * CHAR_SLOT_SZ;
        if (U16(c + 0x92) == 0) free_slots++;
        else if (S8(c + 0x176B) > 0) alive++;
    }
    if (alive >= rf_cap[lv] || free_slots <= rf_spare[lv]) return;

    int first = -1, count = 0;
    for (int t = 0; t < 5; t++) {
        unsigned int r = RF_RANGES + (unsigned int)t * 6;
        if (S16(r) == S16(RF_STAGE_KEY)) { first = U16(r + 2); count = U16(r + 4); break; }
    }
    if (first < 0 || count <= 0) return;

    // Spots: places of enemies already seen in this stage (alive or dead), in a player's room, out
    // of sight. Hosts: seen entries that are dead now (the new enemy takes one's record, +0x176A).
    // Kinds: enemy types of this stage's free (not scripted) entries whose model is loaded now.
    static unsigned char spot[16], host[16], kind[16];
    int ns = 0, nh = 0, nk = 0;
    for (int i = first; i < first + count && i < 256; i++) {
        unsigned int en = RF_ENTRIES + (unsigned int)i * RF_ENTRY_SZ;
        if (U8(en + 0x11) & 0x20) continue;                        // scripted
        if (S8(en + 0xB) <= 0) continue;
        unsigned int type = U8(en + 0xA);
        unsigned int model = U8(RF_TYPES + type * 24 + 0xC);
        if (model >= 0x2B && model < 0x37) continue;               // boss
        if (!rf_model_loaded(model)) continue;
        int dup = 0;
        for (int j = 0; j < nk; j++) if (kind[j] == type) dup = 1;
        if (!dup && nk < 16) kind[nk++] = (unsigned char)type;
        if (!rf_seen[i]) continue;
        if (!rf_entry_alive(i, first_slot) && nh < 16) host[nh++] = (unsigned char)i;
        if (ns >= 16) continue;
        int room = func_8003CB80(S16(en + 8));
        float x = (float)S16(en + 0), y = (float)S16(en + 2), z = (float)S16(en + 4);
        int ok_room = 0, near = 0, bad = 0;
        for (int k = 0; k < np; k++) {
            unsigned int p = pl[k];
            if (U16(p + 0x8E) == (unsigned int)room) ok_room = 1;
            float dx = x - F32(p + 0), dz = z - F32(p + 8);
            float d2 = dx * dx + dz * dz;
            if (d2 < 600.0f * 600.0f) bad = 1;                     // too close
            if (d2 < 3000.0f * 3000.0f) near = 1;
        }
        if (!ok_room || !near || bad) continue;
        for (int k = 0; k < np && !bad; k++) {
            if (rf_seen_by(pl[k], x, y, z)) bad = 1;
        }
        if (bad) continue;
        spot[ns++] = (unsigned char)i;
    }
    if (ns == 0 || nh == 0 || nk == 0) return;

    unsigned int seed = lm_tick * 2654435761u;
    int idx = host[rf_pick(seed, nh)];
    int at = spot[rf_pick(seed >> 8, ns)];
    // Option "reinforcement_kind": 0 Varied (random kind of this stage), 1 Same (the kind of the
    // enemy whose record it takes, as the game had it).
    int type = recomp_get_config_u32("reinforcement_kind") == 1
        ? (int)U8(RF_ENTRIES + (unsigned int)idx * RF_ENTRY_SZ + 0xA)
        : kind[rf_pick(seed >> 16, nk)];

    // The game builds the enemy from the host's record: lend it the spot's place and the new kind
    // for the call, then put the record back as it was.
    unsigned int he = RF_ENTRIES + (unsigned int)idx * RF_ENTRY_SZ;
    unsigned int ae = RF_ENTRIES + (unsigned int)at * RF_ENTRY_SZ;
    unsigned char saved[RF_ENTRY_SZ];
    for (unsigned int b = 0; b < RF_ENTRY_SZ; b++) saved[b] = U8(he + b);
    for (unsigned int b = 0; b < 10; b++) U8(he + b) = U8(ae + b);   // x y z, heading, floor marker
    U8(he + 0xA) = (unsigned char)type;
    int ok = func_8002C86C(idx);
    for (unsigned int b = 0; b < RF_ENTRY_SZ; b++) U8(he + b) = saved[b];
    if (!ok) return;
    rf_timer = 0;

    for (int s = first_slot; s < 8; s++) {
        unsigned int c = CHAR_SLOTS + (unsigned int)s * CHAR_SLOT_SZ;
        if (U16(c + 0x92) != 0 && U8(c + 0x176A) == (unsigned int)idx && S8(c + 0x176B) > 0) {
            rf_obj[s] = U32(c + 0x1740);
            rf_idx[s] = (unsigned char)idx;
            U8(c + 0x18AC) = 0xFF;                                  // no item drop (no farming)
            U8(c + 0x18CC) = 0xFD;                                  // no actor id: scenes never pick it
            ai_slot_check(s, c);                                    // new enemy: fresh AI state first
            ai_alert[s] = 45;                                       // looks all around (Smart/Elite)
            ai_force_look[s] = 1;
            if (recomp_get_config_u32("log") != 0) {
                unsigned int v[6] = { (unsigned int)idx, (unsigned int)at, (unsigned int)type,
                                      U8(c + 0x16F5), (unsigned int)s, (unsigned int)alive + 1 };
                lad_log("rf_spawn", v, 6);
            }
            break;
        }
    }
}
