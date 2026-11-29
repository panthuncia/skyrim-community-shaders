===== d 0x140e85310

/* WARNING: Globals starting with '_' overlap smaller symbols at the same address */

void bhkWorld__Unk_32(bhkWorld *this)

{
  bhkWorld *pbVar1;
  BSReadWriteLock *pBVar2;
  undefined4 uVar3;
  longlong lVar4;
  longlong *plVar5;
  hkpEntity *this_00;
  longlong lVar6;
  float fVar7;
  float fVar8;
  undefined1 uVar9;
  char cVar10;
  uint uVar11;
  uint uVar12;
  undefined4 uVar13;
  longlong lVar14;
  longlong lVar15;
  undefined8 *puVar16;
  longlong lVar17;
  int iVar18;
  uint in_EDX;
  undefined8 *puVar19;
  ulonglong uVar20;
  uint uVar21;
  undefined8 *puVar22;
  ulonglong uVar23;
  int iVar24;
  longlong lVar25;
  longlong unaff_GS_OFFSET;
  undefined1 auVar26 [16];
  undefined1 auVar27 [16];
  undefined1 auVar28 [16];
  float fVar29;
  int local_res8;
  longlong local_118;
  undefined1 local_e8 [168];
  
  lVar4 = *(longlong *)(*(longlong *)(unaff_GS_OFFSET + 0x58) + (ulonglong)_tlsIndex * 8);
  uVar3 = *(undefined4 *)(lVar4 + 0x768);
  *(undefined4 *)(lVar4 + 0x768) = 0x30;
  DAT_14328cd9b = 1;
  DAT_14328cd90 = 0;
  puVar22 = (undefined8 *)0x0;
  _DAT_14328cd94 = 0;
  if (*(int *)(this + 0xc5ec) != 0) {
    FUN_140e89250(this,0,0);
    FUN_140e89770(this);
    FUN_140e89540(this);
  }
  if (((this[0xc5f9] != (bhkWorld)0x0) && (0.0 < DAT_14202c688)) && (0.0 < DAT_14202c690)) {
    lVar14 = (**(code **)(*(longlong *)this + 0x140))(this);
    if (((lVar14 != 0) && (*(longlong *)(lVar14 + 0x430) != 0)) && (bUseWorldLock_HAVOK != '\0')) {
      BSReadWriteLock__LockForWrite((BSReadWriteLock *)(*(longlong *)(lVar14 + 0x430) + 0xc598));
    }
    lVar15 = (**(code **)(*(longlong *)this + 0x138))(this);
    lVar17 = DAT_1431c67d8;
    iVar24 = *(int *)(lVar15 + 0x178);
    if (iVar24 == 3) {
      uVar9 = FUN_140ebc8b0();
      FUN_140edbea0(lVar17,uVar9);
    }
    pbVar1 = this + 0xc548;
    uVar23 = (ulonglong)*(uint *)(this + 0xc558);
    puVar16 = puVar22;
    puVar19 = puVar22;
    if (*(uint *)(this + 0xc558) == 0) goto LAB_140e85499;
    puVar19 = *(undefined8 **)pbVar1;
    while( true ) {
      puVar16 = puVar22;
      if ((int)uVar23 != 0) {
        puVar16 = (undefined8 *)(*(longlong *)pbVar1 + uVar23 * 8);
      }
LAB_140e85499:
      if (puVar19 == puVar16) break;
      plVar5 = (longlong *)*puVar19;
      lVar17 = (**(code **)(*plVar5 + 0x138))(plVar5);
      if (lVar17 == 0) {
        uVar20 = (longlong)puVar19 - *(longlong *)pbVar1 >> 3;
        FUN_140e8bbd0(pbVar1,uVar20 & 0xffffffff);
        uVar23 = (ulonglong)*(uint *)(this + 0xc558);
        puVar19 = puVar22;
        if (*(uint *)(this + 0xc558) != 0) {
          puVar19 = (undefined8 *)(*(longlong *)pbVar1 + (uVar20 & 0xffffffff) * 8);
        }
      }
      else {
        (**(code **)(*plVar5 + 400))(plVar5);
        uVar23 = (ulonglong)*(uint *)(this + 0xc558);
        puVar19 = puVar19 + 1;
      }
    }
    lVar17 = (**(code **)(*(longlong *)this + 0x138))(this);
    if (_BSTimer__QGlobalTimeMultiplier == 0.0) {
      fVar29 = 0.0;
    }
    else {
      fVar29 = DAT_14202c690 / (_LAB_14202c6c0 * _BSTimer__QGlobalTimeMultiplier);
    }
    auVar28._0_4_ = _BSTimer__QGlobalTimeMultiplier * _DAT_1419e2058;
    iVar18 = (int)auVar28._0_4_;
    if ((iVar18 != -0x80000000) && ((float)iVar18 != auVar28._0_4_)) {
      auVar28._4_4_ = auVar28._0_4_;
      auVar28._8_8_ = 0;
      uVar11 = movmskps((int)lVar17,auVar28);
      auVar28._0_4_ = (float)(int)(iVar18 + (uVar11 & 1 ^ 1));
    }
    iVar18 = (int)auVar28._0_4_;
    if (iVar18 < 4) {
      iVar18 = 4;
    }
    auVar28._0_4_ = (float)iVar18 * fVar29;
    if ((float)iVar18 * fVar29 <= DAT_141ad288c) {
      auVar28._0_4_ = DAT_141ad288c;
    }
    *(int *)(lVar17 + 0x3d4) = (int)auVar28._0_4_;
    fVar7 = _gFloatOne;
    *(float *)(lVar17 + 0x3e0) = _gFloatOne / (float)(int)auVar28._0_4_;
    _DAT_14328d690 = DAT_14202c6b0;
    fVar29 = (fVar29 * DAT_14202c6b0 + (fVar7 - DAT_14202c6b0)) * DAT_141ad2860;
    *(float *)(lVar17 + 0x2c4) = fVar29;
    *(float *)(lVar17 + 0x310) = *(float *)(lVar17 + 0x2c8) / fVar29;
    *(float *)(lVar17 + 0x314) = fVar29 / *(float *)(lVar17 + 0x2c8);
    if ((*(int *)(lVar15 + 0xf8) == 0) && (*(char *)(lVar15 + 0x100) == '\0')) {
      if (*(int *)(lVar15 + 0xf0) != 0) {
        FUN_140b3f6f0(lVar15);
      }
      if ((*(int *)(lVar15 + 0x110) == 1) && (*(int *)(lVar15 + 0xf4) != 0)) {
        FUN_140b3f710(lVar15);
      }
    }
    FUN_140b3e6c0(lVar15);
    FUN_140b3e530(lVar15);
    FUN_140b3e4f0(lVar15);
    cVar10 = FUN_140b3e540(lVar15);
    pBVar2 = (BSReadWriteLock *)(this + 0xc5a0);
    if (cVar10 == '\0') {
      do {
        lVar17 = 0;
        FUN_140b3e6d0(lVar15);
        BSReadWriteLock__LockForRead(pBVar2);
        uVar23 = 0;
        if (*(int *)(this + 0xc540) != 0) {
          do {
            (**(code **)(**(longlong **)(*(longlong *)(this + 0xc530) + uVar23 * 8) + 8))();
            uVar11 = (int)uVar23 + 1;
            uVar23 = (ulonglong)uVar11;
          } while (uVar11 < *(uint *)(this + 0xc540));
        }
        if (pBVar2 != (BSReadWriteLock *)0x0) {
          BSReadWriteLock__UnlockForRead(pBVar2);
        }
        if (iVar24 == 3) {
          FUN_140b3e560(lVar15,*(undefined8 *)(DAT_1431c67d8 + 0x28),
                        *(undefined8 *)(DAT_1431c67d8 + 0x30),DAT_14202c690);
        }
        else {
          **(undefined4 **)(lVar15 + 0x288) = 0;
          FUN_140b3e3c0();
          uVar11 = 0x80;
          if (**(uint **)(lVar15 + 0x288) < 0x80) {
            uVar11 = **(uint **)(lVar15 + 0x288);
          }
          if (uVar11 != 0) {
            uVar23 = (ulonglong)uVar11;
            do {
              FUN_140b4e240(lVar15,*(undefined8 *)(lVar17 + 8 + *(longlong *)(lVar15 + 0x288)));
              lVar17 = lVar17 + 8;
              uVar23 = uVar23 - 1;
            } while (uVar23 != 0);
          }
        }
        if (*(int *)(this + 0xc580) != 0) {
          FUN_140edc360(local_e8,3);
          FUN_140edc420(local_e8,this + 0xc578,0,0);
          FUN_140a885e0(*(undefined8 *)(this + 0xc578),*(undefined4 *)(this + 0xc580));
          *(undefined4 *)(this + 0xc580) = 0;
        }
        cVar10 = FUN_140b3e540(lVar15);
      } while (cVar10 == '\0');
    }
    else {
      BSReadWriteLock__LockForRead(pBVar2);
      if (*(int *)(this + 0xc540) != 0) {
        do {
          (**(code **)(**(longlong **)(*(longlong *)(this + 0xc530) + (longlong)puVar22 * 8) + 8))()
          ;
          uVar11 = (int)puVar22 + 1;
          puVar22 = (undefined8 *)(ulonglong)uVar11;
        } while (uVar11 < *(uint *)(this + 0xc540));
      }
      if (pBVar2 != (BSReadWriteLock *)0x0) {
        BSReadWriteLock__UnlockForRead(pBVar2);
      }
    }
    local_res8 = 0;
    if (0 < *(int *)(lVar15 + 0x48)) {
      uVar11 = 0;
      local_118 = 0;
      do {
        lVar17 = *(longlong *)(*(longlong *)(lVar15 + 0x40) + local_118);
        lVar25 = 0;
        uVar21 = uVar11;
        if (0 < *(int *)(lVar17 + 0x68)) {
          do {
            fVar8 = fRam000000014177ae1c;
            fVar7 = fRam000000014177ae18;
            auVar28._0_4_ = fRam000000014177ae14;
            fVar29 = fRam000000014177ae10;
            uVar23 = *(ulonglong *)(lVar17 + 0x60);
            this_00 = *(hkpEntity **)(lVar25 + uVar23);
            if ((this_00 != (hkpEntity *)0x0) && (this_00[0x160] == (hkpEntity)0x4)) {
              if (*(longlong *)(this_00 + 0x18) != 0) {
                lVar6 = *(longlong *)(*(longlong *)(this_00 + 0x18) + 0x10);
                uVar12 = uVar11;
                if ((lVar6 != 0) && (lVar6 != -0x20)) {
                  uVar12 = *(uint *)(lVar6 + 0x4c);
                }
                if (((uVar12 & 0x7f) == 8) ||
                   (uVar12 = (uVar12 & 0x7f) - 0x20, uVar23 = (ulonglong)uVar12, uVar12 < 2))
                goto LAB_140e85976;
              }
              auVar26._4_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x234) - DAT_14193b0d4) &
                                  _UNK_14177a974) <= fRam000000014177ae14);
              auVar26._0_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x230) - DAT_14193b0d0) &
                                  _DAT_14177a970) <= fRam000000014177ae10);
              auVar26._8_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x238) - DAT_14193b0d8) &
                                  _UNK_14177a978) <= fRam000000014177ae18);
              auVar26._12_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x23c) - DAT_14193b0dc) &
                                  _UNK_14177a97c) <= fRam000000014177ae1c);
              uVar12 = movmskps((int)uVar23,auVar26);
              uVar12 = uVar12 & 7;
              if ((char)uVar12 != '\a') {
                hkpEntity__Activate(this_00);
                uVar12 = (**(code **)(*(longlong *)(this_00 + 0x150) + 0x80))
                                   (this_00 + 0x150,&DAT_14193b0d0);
              }
              auVar27._4_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x244) - DAT_14193b0d4) &
                                  _UNK_14177a974) <= auVar28._0_4_);
              auVar27._0_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x240) - DAT_14193b0d0) &
                                  _DAT_14177a970) <= fVar29);
              auVar27._8_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x248) - DAT_14193b0d8) &
                                  _UNK_14177a978) <= fVar7);
              auVar27._12_4_ =
                   -(uint)((float)((uint)(*(float *)(this_00 + 0x24c) - DAT_14193b0dc) &
                                  _UNK_14177a97c) <= fVar8);
              uVar13 = movmskps(uVar12,auVar27);
              if (((byte)uVar13 & 7) != 7) {
                hkpEntity__Activate(this_00);
                (**(code **)(*(longlong *)(this_00 + 0x150) + 0x88))(this_00 + 0x150,&DAT_14193b0d0)
                ;
              }
            }
LAB_140e85976:
            uVar21 = uVar21 + 1;
            lVar25 = lVar25 + 8;
          } while ((int)uVar21 < *(int *)(lVar17 + 0x68));
        }
        local_res8 = local_res8 + 1;
        local_118 = local_118 + 8;
      } while (local_res8 < *(int *)(lVar15 + 0x48));
    }
    lVar17 = 0;
    BSReadWriteLock__LockForRead(pBVar2);
    uVar23 = 0;
    if (*(int *)(this + 0xc540) != 0) {
      do {
        (**(code **)(**(longlong **)(*(longlong *)(this + 0xc530) + uVar23 * 8) + 0x10))();
        uVar11 = (int)uVar23 + 1;
        uVar23 = (ulonglong)uVar11;
      } while (uVar11 < *(uint *)(this + 0xc540));
    }
    if (pBVar2 != (BSReadWriteLock *)0x0) {
      BSReadWriteLock__UnlockForRead(pBVar2);
    }
    auVar28._0_4_ = DAT_14202c688;
    uVar11 = DAT_141774410;
    fVar29 = DAT_1417743e8;
    if ((((in_EDX & 1) == 0) && (*(longlong *)(this + 0x10) != 0)) &&
       (iVar24 = 0, 0 < *(int *)(this + 0xc568))) {
      do {
        if ((*(longlong **)(lVar17 + *(longlong *)(this + 0xc560)) != (longlong *)0x0) &&
           (fVar29 < (float)((uint)auVar28._0_4_ & uVar11))) {
          (**(code **)(**(longlong **)(lVar17 + *(longlong *)(this + 0xc560)) + 0x30))();
        }
        iVar24 = iVar24 + 1;
        lVar17 = lVar17 + 8;
      } while (iVar24 < *(int *)(this + 0xc568));
    }
    if (((lVar14 != 0) && (*(longlong *)(lVar14 + 0x430) != 0)) && (bUseWorldLock_HAVOK != '\0')) {
      BSReadWriteLock__UnlockForWrite((BSReadWriteLock *)(*(longlong *)(lVar14 + 0x430) + 0xc598));
    }
  }
  pBVar2 = (BSReadWriteLock *)(this + 0xc5a0);
  BSReadWriteLock__LockForWrite(pBVar2);
  if (*(longlong *)(this + 0xc530) != 0) {
    *(undefined4 *)(this + 0xc540) = 0;
  }
  if (pBVar2 != (BSReadWriteLock *)0x0) {
    BSReadWriteLock__UnlockForWrite(pBVar2);
  }
  if (*(int *)(this + 0xc5e8) != 0) {
    FUN_140e88ac0(this);
  }
  DAT_14328cd9b = 0;
  *(undefined4 *)(lVar4 + 0x768) = uVar3;
  return;
}


