/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/* The headless half of the engine, linked with libtrench_sim alone: no raylib, no GL, no X11, no
   window. Everything here runs on a server with no display at all. */
#include "core/file.h"
#include "core/iso_grid.h"
#include "core/net_clock.h"
#include "core/object.h"
#include "core/rig_file.h"
#include "core/transform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void Check(bool ok, const char *what)
{
    if (!ok)
    {
        failures++;
        printf("FAIL: %s\n", what);
    }
}
static void ObjectsChecks(void)
{
    EngineObjects objects;
    Check(EngineObjectsInit(&objects), "an object pool initialises headlessly");
    Check(!EngineObjectsInit(NULL), "a null pool is refused");
    EngineObjectsFree(&objects);
    EngineObjectsFree(NULL);
}
static void FileChecks(void)
{
    const char *path = "headless_sim_file.txt";
    CoreAtomicFile atomic;
    FILE *file = CoreAtomicBegin(&atomic, path);
    Check(file != NULL, "an atomic save opens its temporary");
    if (file)
        fputs("headless\n", file);
    Check(CoreAtomicCommit(&atomic, true), "a successful atomic save replaces the destination");
    char *text = CoreReadFile(path);
    Check(text && strcmp(text, "headless\n") == 0, "the saved text reads back whole");
    CoreFreeFile(text);
    /* A failed save leaves the old file intact and takes the temporary with it. */
    file = CoreAtomicBegin(&atomic, path);
    if (file)
        fputs("interrupted", file);
    Check(!CoreAtomicCommit(&atomic, false), "a failed atomic save does not replace the destination");
    text = CoreReadFile(path);
    Check(text && strcmp(text, "headless\n") == 0, "the old file survives a failed save");
    CoreFreeFile(text);
    Check(CoreReadFile("headless_sim_no_such_file") == NULL, "a missing file reads as NULL");
    remove(path);
    remove("headless_sim_file.txt.tmp");
}
static void GridChecks(void)
{
    IsoHex origin = {0, 0};
    Check(IsoHexDistance(origin, origin) == 0, "a hex is no steps from itself");
    for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
    {
        IsoHex neighbour = IsoHexNeighbour(origin, (IsoDir)dir);
        Check(IsoHexDistance(origin, neighbour) == 1, "every neighbour is one step away");
        Check(IsoHexDistance(neighbour, origin) == 1, "hex distance is symmetric");
    }
}
static void TransformChecks(void)
{
    Matrix m = TransformMatrix(TransformIdentity());
    Check(fabsf(m.m0 - 1) < 1e-6f && fabsf(m.m5 - 1) < 1e-6f && fabsf(m.m10 - 1) < 1e-6f &&
              fabsf(m.m15 - 1) < 1e-6f && fabsf(m.m12) < 1e-6f && fabsf(m.m13) < 1e-6f &&
              fabsf(m.m14) < 1e-6f,
          "an identity transform makes an identity matrix");
    Transform t = TransformIdentity();
    t.translation = (Vector3){1, 2, 3};
    m = TransformMatrix(t);
    Check(fabsf(m.m12 - 1) < 1e-6f && fabsf(m.m13 - 2) < 1e-6f && fabsf(m.m14 - 3) < 1e-6f,
          "translation lands in the matrix's last column");
}
static void NetClockChecks(void)
{
    CoreNetClock clock;
    Check(CoreNetClockInit(&clock, 60, 20), "a server clock starts at 60 ticks and 20 snapshots");
    Check(!CoreNetClockInit(&clock, 0, 20), "a zero tick rate is refused");
    Check(CoreNetClockInit(&clock, 60, 20), "the clock restarts after a refusal");
    Check(CoreNetClockAdvance(&clock, 1.0 / 60.0, 10) == 1, "one sixtieth of a second is one tick");
    Check(CoreNetClockAdvance(&clock, 0.5, 4) == 4, "a stall is capped at the ceiling");
    Check(CoreNetClockNow() >= 0, "monotonic time needs no window");
}
static void RigChecks(void)
{
    /* A truncated .rig: the magic alone, then a header cut short. Both must be refused, leaving
       the rig zeroed, without touching anything a window would provide. */
    const char *path = "headless_sim_truncated.rig";
    FILE *file = fopen(path, "wb");
    Check(file != NULL, "the truncated rig fixture opens");
    if (file)
    {
        fwrite("RIGB", 1, 4, file);
        fclose(file);
    }
    CoreRigFile rig;
    Check(!CoreRigFileLoad(&rig, path), "a rig cut after its magic is refused");
    Check(!rig.bones && !rig.clips && rig.boneCount == 0, "a refused rig is left zeroed");
    CoreRigFileFree(&rig);
    file = fopen(path, "wb");
    if (file)
    {
        static const unsigned char partial[10] = {'R', 'I', 'G', 'B', 0, 0, 0, 0, 1, 0};
        fwrite(partial, 1, sizeof partial, file);
        fclose(file);
    }
    Check(!CoreRigFileLoad(&rig, path), "a rig with a truncated header is refused");
    CoreRigFileFree(&rig);
    Check(!CoreRigFileLoad(&rig, "headless_sim_no_such_rig"), "a missing rig is refused");
    remove(path);
}
int main(void)
{
    ObjectsChecks();
    FileChecks();
    GridChecks();
    TransformChecks();
    NetClockChecks();
    RigChecks();
    if (failures)
    {
        printf("headless sim: %d FAILURES\n", failures);
        return 1;
    }
    printf("headless sim: PASS\n");
    return 0;
}