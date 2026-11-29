===== d 0x140732660

/* WARNING: Globals starting with '_' overlap smaller symbols at the same address */

void PlayerCharacter__Update(PlayerCharacter *this,float p0)

{
  longlong *plVar1;
  TESObjectREFR *pTVar2;
  int *piVar3;
  longlong lVar4;
  longlong *plVar5;
  int iVar6;
  int iVar7;
  char cVar8;
  bool bVar9;
  char cVar10;
  int iVar11;
  uint uVar12;
  NiAVObject *pNVar13;
  TESObjectREFR *pTVar14;
  undefined8 uVar15;
  NiAVObject *p0_00;
  TESObjectREFR *pTVar16;
  FixedStrings *pFVar17;
  longlong lVar18;
  undefined8 uVar19;
  BSFaceGenAnimationData *pBVar20;
  longlong lVar21;
  longlong *plVar22;
  longlong *plVar23;
  uint uVar24;
  PlayerCharacter *pPVar25;
  longlong lVar26;
  longlong *plVar27;
  undefined1 uVar28;
  ulonglong in_R9;
  longlong unaff_GS_OFFSET;
  float fVar29;
  float fVar30;
  undefined4 uVar31;
  undefined4 uVar32;
  float fVar33;
  float fVar34;
  float local_res8 [2];
  float local_res18 [2];
  undefined4 local_res20 [2];
  ulonglong in_stack_fffffffffffffdb8;
  PlayerCharacter *local_228;
  undefined4 local_220;
  undefined4 local_21c;
  undefined4 local_218;
  uint local_214;
  undefined4 local_210;
  undefined8 *local_208;
  undefined4 local_200;
  undefined4 local_1fc;
  TESObjectREFR *local_1f8;
  TESObjectREFR *local_1f0;
  float local_1e8 [2];
  undefined8 local_1e0;
  longlong lStack_1d8;
  undefined4 local_1d0;
  uint local_1c8 [2];
  undefined4 local_1c0;
  undefined4 local_1bc;
  float local_1b8;
  undefined4 local_1b0;
  undefined4 local_1ac;
  undefined4 local_1a8;
  float local_198;
  float local_194;
  float local_190;
  undefined4 local_18c;
  undefined8 local_188;
  longlong lStack_180;
  undefined4 local_178;
  undefined4 local_170 [3];
  undefined1 local_164 [4];
  undefined8 *local_160;
  undefined **local_158;
  undefined8 *local_150;
  undefined **local_148;
  undefined8 *local_140;
  undefined8 *local_138;
  undefined4 *local_130;
  uint *local_128;
  undefined8 local_120;
  TESObjectREFR *local_118;
  TESObjectREFR *local_110;
  undefined **local_108 [5];
  undefined1 local_e0 [8];
  undefined1 local_d8 [40];
  undefined4 local_b0;
  
  local_120 = 0xfffffffffffffffe;
  lVar4 = *(longlong *)(*(longlong *)(unaff_GS_OFFSET + 0x58) + (ulonglong)_tlsIndex * 8);
  local_210 = *(undefined4 *)(lVar4 + 0x768);
  *(undefined4 *)(lVar4 + 0x768) = 0x69;
  if (DAT_14319b800 != 0) {
    local_res20[0] = _gBarterMenu_TargetRefHandle;
    cVar8 = FUN_140548620(uRam0000000143137780,local_res20);
    if (cVar8 == '\0') {
      in_R9 = (ulonglong)DAT_14319b7e7;
      (**(code **)(*(longlong *)this + 0x5c8))(this,DAT_14319b800,DAT_14319b7e6);
    }
  }
  FUN_14074b890(this);
  FUN_140744470(this);
  bVar9 = false;
  pPVar25 = this + 0x740;
  lVar26 = 10;
  do {
    if (*(longlong *)(pPVar25 + -8) != 0) {
      FUN_1402e92a0(this,*(longlong *)(pPVar25 + -8),0);
      *(longlong *)(pPVar25 + -8) = 0;
      bVar9 = true;
    }
    if (*(longlong *)pPVar25 != 0) {
      FUN_1402e92a0(this,*(longlong *)pPVar25,1);
      *(longlong *)pPVar25 = 0;
      bVar9 = true;
    }
    pPVar25 = pPVar25 + 0x10;
    lVar26 = lVar26 + -1;
  } while (lVar26 != 0);
  if ((bVar9) &&
     ((cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x88),
      cVar8 != '\0' ||
      (cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x158),
      cVar8 != '\0')))) {
    pNVar13 = (NiAVObject *)(**(code **)(*(longlong *)this + 0x378))(this,0);
    lVar26 = 2;
    do {
      if (pNVar13 != (NiAVObject *)0x0) {
        (**(code **)(*(longlong *)pNVar13 + 0x178))(pNVar13);
        local_200 = 0;
        local_1fc = 0x2000;
        NiAVObject__Update(pNVar13,(NiUpdateData *)&local_200);
        FUN_1414a28b0(_BSShaderManager__State__GetSingleton,pNVar13,0);
      }
      pNVar13 = (NiAVObject *)(**(code **)(*(longlong *)this + 0x378))(this,1);
      lVar26 = lVar26 + -1;
    } while (lVar26 != 0);
  }
  FUN_14074cdc0(this,p0);
  FUN_140661510(this);
  _DAT_14319b7f0 = 0;
  pTVar14 = TESObjectREFR__FindReferenceFor3D(*(NiAVObject **)(this + 0x9d0));
  if (pTVar14 != (TESObjectREFR *)0x0) {
    LOCK();
    *(int *)(pTVar14 + 0x28) = *(int *)(pTVar14 + 0x28) + 1;
    UNLOCK();
  }
  plVar27 = *(longlong **)(this + 0x9d0);
  local_118 = pTVar14;
  if (plVar27 != (longlong *)0x0) {
    *(undefined8 *)(this + 0x9d0) = 0;
    LOCK();
    plVar5 = plVar27 + 1;
    lVar26 = *plVar5;
    *(int *)plVar5 = (int)*plVar5 + -1;
    UNLOCK();
    if ((int)lVar26 == 1) {
      (**(code **)(*plVar27 + 8))();
    }
  }
  uVar28 = (undefined1)in_R9;
  *(undefined8 *)(this + 0x9b0) = 0;
  if ((DAT_14319ba18 != (longlong *)0x0) || (DAT_14319ba10 != 0)) {
    plVar27 = &DAT_14319ba10;
    do {
      while( true ) {
        plVar5 = (longlong *)*plVar27;
        lVar26 = (**(code **)(*plVar5 + 0x380))(plVar5);
        if (lVar26 != 0) break;
LAB_14073290f:
        plVar27 = DAT_14319ba18;
        uVar28 = (undefined1)in_R9;
        if ((DAT_14319ba18 == (longlong *)0x0) && (DAT_14319ba10 == 0)) goto LAB_14073295e;
        plVar22 = &DAT_14319ba10;
        plVar23 = &DAT_14319ba10;
        do {
          if ((longlong *)*plVar23 == plVar5) {
            if (plVar23 == &DAT_14319ba10) {
              if (DAT_14319ba18 == (longlong *)0x0) {
                DAT_14319ba10 = 0;
                goto LAB_14073295e;
              }
              DAT_14319ba10 = *DAT_14319ba18;
              plVar5 = DAT_14319ba18 + 1;
              DAT_14319ba18 = (longlong *)DAT_14319ba18[1];
              *plVar5 = 0;
              FUN_14017a0c0(plVar27,0,0);
              plVar23 = plVar27;
            }
            else {
              plVar22[1] = plVar23[1];
              plVar23[1] = 0;
              FUN_14017a0c0(plVar23,0,0);
            }
            thunk_FUN_14011bd80(plVar23);
            break;
          }
          plVar1 = plVar23 + 1;
          plVar22 = plVar23;
          plVar23 = (longlong *)*plVar1;
        } while ((longlong *)*plVar1 != (longlong *)0x0);
        uVar28 = (undefined1)in_R9;
        plVar27 = &DAT_14319ba10;
        if ((DAT_14319ba18 == (longlong *)0x0) && (DAT_14319ba10 == 0)) goto LAB_14073295e;
      }
      cVar8 = FUN_14072ee70(this,lVar26);
      uVar28 = (undefined1)in_R9;
      if (cVar8 == '\0') {
        *(uint *)(lVar26 + 0xf4) = *(uint *)(lVar26 + 0xf4) & 0xfffffffe;
        in_R9 = 0;
        FUN_140e87800(lVar26,1);
        goto LAB_14073290f;
      }
      plVar27 = (longlong *)plVar27[1];
    } while (plVar27 != (longlong *)0x0);
  }
LAB_14073295e:
  pNVar13 = (NiAVObject *)0x0;
  AIProcess__Update3DModel_Impl(*(AIProcess **)(this + 0xf8),(Actor *)this);
  if (pTVar14 != (TESObjectREFR *)0x0) {
    LOCK();
    pTVar16 = pTVar14 + 0x28;
    iVar11 = *(int *)pTVar16;
    *(int *)pTVar16 = *(int *)pTVar16 + -1;
    UNLOCK();
    if ((iVar11 - 1U & 0x3ff) == 0) {
      (**(code **)(*(longlong *)(pTVar14 + 0x20) + 8))();
    }
  }
  lVar26 = FUN_140742ee0(this);
  if (lVar26 != 0) {
    uVar15 = FUN_140742ee0(this);
    FUN_1407440c0(this,6,uVar15);
  }
  lVar26 = Actor__GetCharacterController(this);
  if ((lVar26 != 0) && (plVar27 = (longlong *)FUN_140ea0690(lVar26), plVar27 != (longlong *)0x0)) {
    uVar15 = (**(code **)(*plVar27 + 0x80))(plVar27);
    p0_00 = (NiAVObject *)FUN_140e827d0(uVar15,0);
    pTVar16 = TESObjectREFR__FindReferenceFor3D(p0_00);
    pTVar14 = (TESObjectREFR *)pNVar13;
    if (pTVar16 != (TESObjectREFR *)0x0) {
      LOCK();
      *(int *)(pTVar16 + 0x28) = *(int *)(pTVar16 + 0x28) + 1;
      UNLOCK();
      if (pTVar16[0x1a] == (TESObjectREFR)0x3e) {
        pTVar14 = pTVar16;
      }
    }
    if (pTVar16 != (TESObjectREFR *)0x0) {
      LOCK();
      pTVar2 = pTVar16 + 0x28;
      iVar11 = *(int *)pTVar2;
      *(int *)pTVar2 = *(int *)pTVar2 + -1;
      UNLOCK();
      if ((iVar11 - 1U & 0x3ff) == 0) {
        (**(code **)(*(longlong *)(pTVar16 + 0x20) + 8))();
      }
    }
    if (((pTVar14 != (TESObjectREFR *)0x0) && ((*(uint *)(pTVar14 + 0xe8) >> 0x1a & 1) == 0)) &&
       (*(float *)(this + 0x120) <= 0.0)) {
      FUN_14068d320(this,_LAB_141ffbb37_1);
    }
  }
  iVar11 = *(int *)(this + 0x898);
  iVar7 = 0xf;
  while (iVar6 = iVar11, iVar6 < 0xf) {
    lVar26 = (longlong)iVar6;
    if (((0.0 < *(float *)(this + lVar26 * 0xc + 0x7e4)) || (iVar6 == 4)) || (iVar6 == 7)) {
      *(float *)(this + lVar26 * 0xc + 0x7e4) =
           *(float *)(this + lVar26 * 0xc + 0x7e4) - _INISettingCollection__GetSingleton_1;
      iVar11 = *(int *)(this + lVar26 * 0xc + 0x7ec);
      iVar7 = iVar6;
    }
    else {
      if (iVar7 == 0xf) {
        *(undefined4 *)(this + 0x898) = *(undefined4 *)(this + lVar26 * 0xc + 0x7ec);
      }
      else {
        *(undefined4 *)(this + ((longlong)iVar7 + 0xa9) * 0xc) =
             *(undefined4 *)(this + lVar26 * 0xc + 0x7ec);
      }
      iVar11 = *(int *)(this + lVar26 * 0xc + 0x7ec);
      *(undefined4 *)(this + lVar26 * 0xc + 0x7ec) = 0x10;
    }
  }
  FUN_140713710(*(undefined8 *)(this + 0xf8),this);
  lVar26 = Actor__GetCharacterController(this);
  if (lVar26 == 0) {
LAB_140732c76:
    FUN_140744200(this,7);
  }
  else {
    lVar26 = FUN_140ea05b0(lVar26);
    if ((lVar26 != 0) && (lVar26 = hkpRigidBody__sub(*(undefined8 *)(lVar26 + 0x10)), lVar26 != 0))
    {
      pNVar13 = *(NiAVObject **)(lVar26 + 0x10);
    }
    pTVar14 = TESObjectREFR__FindReferenceFor3D(pNVar13);
    local_110 = pTVar14;
    bVar9 = false;
    if (pTVar14 != (TESObjectREFR *)0x0) {
      LOCK();
      *(int *)(pTVar14 + 0x28) = *(int *)(pTVar14 + 0x28) + 1;
      UNLOCK();
      cVar8 = FUN_1402f9440(pTVar14);
      if ((cVar8 != '\0') &&
         (bVar9 = false, *(float *)(pTVar14 + 0x5c) + DAT_141ad28d4 < *(float *)(this + 0x5c))) {
        bVar9 = true;
      }
    }
    if (pTVar14 != (TESObjectREFR *)0x0) {
      LOCK();
      pTVar16 = pTVar14 + 0x28;
      iVar11 = *(int *)pTVar16;
      *(int *)pTVar16 = *(int *)pTVar16 + -1;
      UNLOCK();
      if ((iVar11 - 1U & 0x3ff) == 0) {
        (**(code **)(*(longlong *)(pTVar14 + 0x20) + 8))();
      }
    }
    if ((!bVar9) || ((*(uint *)(this + 200) & 0x3c000) != 0)) goto LAB_140732c76;
    if (*(int *)(this + 0x840) == 0x10) {
      FUN_1407440c0(this,7);
    }
  }
  cVar8 = Actor__IsOnMount(this);
  if (((cVar8 == '\0') && ((*(uint *)(this + 200) & 0x3c000) == 0xc000)) &&
     ((DAT_143272ed8 != *(float *)(_PlayerControls__GetSingleton + 0x24) ||
      (DAT_143272edc != *(float *)(_PlayerControls__GetSingleton + 0x28))))) {
    uVar15 = FUN_1407127c0(*(undefined8 *)(this + 0xf8),local_164);
    local_1f8 = (TESObjectREFR *)0x0;
    BSPointerHandleManagerInterface__GetSmartPointer_1(uVar15,&local_1f8);
    pTVar14 = local_1f8;
    if (local_1f8 != (TESObjectREFR *)0x0) {
      (**(code **)(*(longlong *)local_1f8 + 0x50))(local_1f8,0x80000000);
      in_stack_fffffffffffffdb8 = CONCAT44((int)(in_stack_fffffffffffffdb8 >> 0x20),1);
      uVar28 = 0;
      TESObjectREFR__ActivateRef(pTVar14,(TESObjectREFR *)this,0,(TESBoundObject *)0x0,1,false);
      LOCK();
      pTVar16 = pTVar14 + 0x28;
      iVar11 = *(int *)pTVar16;
      *(int *)pTVar16 = *(int *)pTVar16 + -1;
      UNLOCK();
      if ((iVar11 - 1U & 0x3ff) == 0) {
        (**(code **)(*(longlong *)(pTVar14 + 0x20) + 8))();
      }
    }
  }
  if (((byte)this[0xbe2] & 0x10) != 0) {
    this[0xbe2] = (PlayerCharacter)((byte)this[0xbe2] & 0xef);
    FUN_140735700(this,1);
    goto LAB_140733aed;
  }
  local_220 = *(undefined4 *)(this + 0x7e0);
  local_1f0 = (TESObjectREFR *)0x0;
  BSPointerHandleManagerInterface__GetSmartPointer_1(&local_220,&local_1f0);
  pTVar14 = local_1f0;
  if (local_1f0 != (TESObjectREFR *)0x0) {
    if ((*(uint *)(this + 200) & 0x1e00000) == 0) {
      TESObjectREFR__ActivateRef(local_1f0,(TESObjectREFR *)this,0,(TESBoundObject *)0x0,1,false);
    }
    CreateRefHandle(&local_21c,0);
    *(undefined4 *)(this + 0x7e0) = local_21c;
    LOCK();
    pTVar16 = pTVar14 + 0x28;
    iVar11 = *(int *)pTVar16;
    *(int *)pTVar16 = *(int *)pTVar16 + -1;
    UNLOCK();
    if ((iVar11 - 1U & 0x3ff) == 0) {
      (**(code **)(*(longlong *)(pTVar14 + 0x20) + 8))();
    }
    goto LAB_140733aed;
  }
  local_208 = (undefined8 *)0x0;
  cVar8 = FUN_140662910(this,&local_208);
  if (cVar8 != '\0') {
    FUN_140e999e0(local_208);
  }
  cVar8 = (**(code **)(*(longlong *)this + 0x4c8))(this,0);
  if ((((cVar8 == '\0') && ((*(uint *)(this + 200) & 0x1e00000) != 0x200000)) &&
      (*(int *)(this + 0x8ec) == 0)) && (((byte)this[0xbe2] & 6) == 0)) {
    FUN_1406c4d90(this,0);
  }
  if (*(int *)(_VATS__GetSingleton + 0x20) == 4) {
    FUN_1407f22b0();
  }
  fVar29 = _gFloatOne;
  if (LAB_14201425b_1 == '\0') {
    fVar30 = *(float *)(_PlayerCamera__GetSingleton + 0x154);
    Character__GetRotationX(this);
    fVar34 = fVar29;
    if (LAB_14201425b_1 == '\0') {
      fVar33 = (float)_GameSettingCollection__GetSingleton_2;
      if (fVar33 < _LAB_142014253_1 + _LAB_142014257_1) {
        fVar34 = (fVar33 - _LAB_142014257_1) /
                 ((_LAB_142014253_1 + _LAB_142014257_1) - _LAB_142014257_1);
      }
      LAB_14201425b_1 = _LAB_142014253_1 + _LAB_142014257_1 < fVar33;
      fVar34 = cosf(DAT_141ad2878 - fVar34 * DAT_141ad2878);
      if (fVar34 <= 0.0) {
        fVar34 = 0.0;
      }
      if (fVar29 <= fVar34) {
        fVar34 = fVar29;
      }
    }
    lVar26 = _PlayerCamera__GetSingleton;
    fVar33 = (_LAB_14201424b_1 - _LAB_142014243_1) * fVar34 + _LAB_142014243_1;
    fVar34 = (_LAB_14201424f_1 - _LAB_142014247_1) * fVar34 + _LAB_142014247_1;
    if ((*(uint *)(this + 200) & 0x3c000) == 0) {
      Actor__SetHeading((Actor *)this,fVar33);
      Actor__SetLooking((Actor *)this,fVar34);
    }
    else {
      lVar21 = *(longlong *)(_PlayerCamera__GetSingleton + 0x28);
      if (lVar21 == *(longlong *)(_PlayerCamera__GetSingleton + 0xb8)) {
        fVar30 = (float)(**(code **)(*(longlong *)this + 0x520))(this,0);
        PlayerCamera__SetSittingRotation(lVar26,fVar33 - fVar30);
        Actor__SetLooking((Actor *)this,fVar34);
      }
      else {
        bVar9 = false;
        if (lVar21 != 0) {
          bVar9 = 8 < *(uint *)(lVar21 + 0x18);
        }
        if (bVar9) {
          local_1e8[0] = fVar33 - fVar30;
          local_1e8[1] = 0.0;
          FUN_1408e3390(_PlayerCamera__GetSingleton,local_1e8);
        }
      }
    }
  }
  lVar26 = Actor__GetEquippedWeapon(this,0);
  if (((lVar26 != 0) && ((*(char *)(lVar26 + 0x19d) - 7U & 0xfd) == 0)) &&
     (bVar9 = Actor__IsAttacking((Actor *)this), bVar9)) {
    local_res8[0] = 0.0;
    if (*(char *)(_PlayerCamera__GetSingleton + 0x161) != '\0') {
      local_res8[0] = fRam00000001430fda20;
      if (*(float **)(lVar26 + 0x168) != (float *)0x0) {
        local_res8[0] = **(float **)(lVar26 + 0x168);
      }
      uVar28 = SUB81(local_res8,0);
      BGSEntryPoint__HandleEntryPoint(0x14,this,lVar26);
    }
    pFVar17 = FixedStrings__GetSingleton();
    IAnimationGraphManagerHolder__SetGraphVariableFloat
              ((IAnimationGraphManagerHolder *)(this + 0x38),pFVar17 + 0x378,local_res8[0]);
  }
  FUN_14096d030(_SubtitleManager__GetSingleton);
  if (local_208 != (undefined8 *)0x0) {
    LOCK();
    piVar3 = (int *)(local_208 + 1);
    iVar11 = *piVar3;
    *piVar3 = *piVar3 + -1;
    UNLOCK();
    if (iVar11 == 1) {
      (**(code **)*local_208)(local_208,1);
    }
  }
  iVar11 = ActorProcess__GetFadeState(*(undefined8 *)(this + 0xf8));
  if ((iVar11 != 0) && (cVar8 = FUN_1406eb630(*(undefined8 *)(this + 0xf8),this,0), cVar8 != '\0'))
  {
    if (*(int *)(this + 0x8c8) != 0) {
      PlayerCharacter__DestroyMouseSprings(this);
    }
    Actor__Update((Actor *)this,p0);
    FUN_140733d10(this);
    goto LAB_140733aed;
  }
  cVar8 = Actor__IsOnFlyingMount(this);
  if (((byte)this[0xbe2] & 0xe) == 0) {
    lVar21 = *(longlong *)this;
    cVar10 = (**(code **)(lVar21 + 0x4c8))(this,0);
    if (cVar10 != '\0') goto LAB_140733ad2;
    if (*(longlong *)(*(longlong *)(_PlayerCharacter__GetSingleton + 0xf8) + 0x20) != 0) {
      FUN_1406d6e30(*(undefined8 *)(this + 0xf8));
    }
    lVar18 = ActorProcess__GetRunOncePackage(*(undefined8 *)(this + 0xf8));
    if (lVar18 != 0) {
      ActorProcess__ClearRunOncePackage(*(undefined8 *)(this + 0xf8),_PlayerCharacter__GetSingleton)
      ;
    }
    cVar10 = ActorProcess__IsGreetingPlayer(*(undefined8 *)(this + 0xf8));
    if (cVar10 == '\0') {
      cVar10 = FUN_1406e2010(*(undefined8 *)(this + 0xf8));
      if (cVar10 == '\0') {
        *(uint *)(this + 0xe8) = *(uint *)(this + 0xe8) & 0xfeffffff;
      }
      else {
        FUN_1406e1e40(*(undefined8 *)(this + 0xf8),_PlayerCharacter__GetSingleton);
        (**(code **)(*(longlong *)this + 0x200))(this);
        FUN_14068f4e0(this,0);
      }
    }
    else {
      uVar28 = 0;
      lVar21 = 0;
      FUN_1406d71e0(*(undefined8 *)(this + 0xf8),this,0,0,
                    in_stack_fffffffffffffdb8 & 0xffffffffffffff00,0,1,0);
      FUN_14068f4e0(this,0);
      (**(code **)(*(longlong *)this + 0x200))(this);
    }
    FUN_1406ecbc0(*(undefined8 *)(this + 0xf8),this);
    if ((((byte)this[0xbe1] & 0x40) != 0) &&
       (*(float *)(this + 0x904) = _INISettingCollection__GetSingleton_1 + *(float *)(this + 0x904),
       DAT_141ad28b4 < *(float *)(this + 0x904))) {
      this[0xbe1] = (PlayerCharacter)((byte)this[0xbe1] & 0xbf);
      *(undefined4 *)(this + 0x904) = 0;
    }
    uVar31 = *(undefined4 *)(this + 0x54);
    uVar32 = *(undefined4 *)(this + 0x58);
    fVar30 = *(float *)(this + 0x5c);
    if ((*(int *)(this + 0xafc) == 1) && (*(int *)(this + 0x8c8) != 0)) {
      FUN_140740940(this);
    }
    FUN_140741d80(this);
    if ((*(char *)(_PlayerCamera__GetSingleton + 0x161) != '\0') &&
       (cVar10 = (**(code **)(*(longlong *)(this + 0xa0) + 0x20))(), cVar10 == '\0')) {
      pPVar25 = this + 0xb8;
      fVar34 = (float)(**(code **)(*(longlong *)pPVar25 + 8))(pPVar25,0x1a);
      local_res18[0] = _LAB_1420057bf_1;
      uVar28 = SUB81(local_res18,0);
      BGSEntryPoint__HandleEntryPoint(0x1b,this,lVar26);
      lVar21 = 0;
      (**(code **)(*(longlong *)pPVar25 + 0x30))
                (pPVar25,2,0x1a,
                 (DAT_141769578 / _BSTimer__QGlobalTimeMultiplierTarget) * p0 * local_res18[0]);
      if ((0.0 < fVar34) &&
         (fVar34 = (float)(**(code **)(*(longlong *)pPVar25 + 8))(pPVar25,0x1a), fVar34 <= 0.0)) {
        ActorProcess__SetActorValueRegenDelay(*(undefined8 *)(this + 0xf8),0x1a,_LAB_1420057d7_1);
        HUDMenu__FlashMeter(kStamina);
        *(uint *)(this + 0xcc) = *(uint *)(this + 0xcc) & 0xfffffeff;
      }
    }
    if (((*(uint *)(this + 0x204) >> 0xc & 1) == 0) &&
       (lVar26 = FUN_14015f7c0(this + 0x70), lVar26 != 0)) {
      FUN_1401694d0(this + 0x70);
    }
    FUN_140711020(*(undefined8 *)(this + 0xf8),this);
    if (((byte)this[0xbe1] & 4) != 0) {
      FUN_1407369a0(this);
    }
    if ((DAT_1420f6a44 == '\0') && (LAB_142014097_1 == '\0')) {
      PlayerCharacter__sub(this,0);
    }
    else {
      if ((*(uint *)(this + 0x10) >> 4 & 1) == 0) {
        plVar27 = (longlong *)Actor__GetCharacterController(this);
        if (plVar27 != (longlong *)0x0) {
          local_198 = *(float *)(this + 0x54) * _bhkWorld__GetWorldScale;
          local_194 = *(float *)(this + 0x58) * _bhkWorld__GetWorldScale;
          local_190 = *(float *)(this + 0x5c) * _bhkWorld__GetWorldScale;
          local_18c = 0;
          uVar28 = 0;
          lVar21 = CONCAT71((int7)((ulonglong)lVar21 >> 8),1);
          (**(code **)(*plVar27 + 0x18))(plVar27,&local_198,lVar21);
          (**(code **)(*plVar27 + 0x38))(plVar27,&DAT_14193b0d0);
        }
        PlayerCharacter__sub(this,1);
      }
      local_1b8 = fVar30 + (*(float *)(this + 0x5c) - fVar30) * p0;
      lVar21 = CONCAT71((int7)((ulonglong)lVar21 >> 8),1);
      local_1c0 = uVar31;
      local_1bc = uVar32;
      (**(code **)(*(longlong *)this + 0x548))(this,&local_1c0,lVar21);
    }
    Actor__Update((Actor *)this,p0);
    if (((bBorderRegionsEnabled_General != '\0') && (*(char *)(_TES__GetSingleton + 0x137) == '\0'))
       && (*(char *)(_TES__GetSingleton + 0x138) == '\0')) {
      cVar10 = Actor__IsOnFlyingMount(this);
      if (cVar10 == '\0') {
        if ((*(char *)(_PlayerRegionState__GetSingleton + 0x40) == '\0') &&
           (lVar26 = TESObjectREFR__GetWorldSpace(this), lVar26 != 0)) {
          uVar15 = TESObjectREFR__GetWorldSpace(this);
          cVar10 = FUN_1403075a0(uVar15);
          if (cVar10 != '\0') goto LAB_1407334f6;
        }
        bVar9 = true;
      }
      else {
LAB_1407334f6:
        bVar9 = false;
      }
      local_228 = (PlayerCharacter *)0x0;
      if (bVar9) {
LAB_140733593:
        FUN_140735aa0(this);
      }
      else {
        bVar9 = Actor__GetMount((Actor *)this,(undefined *)&local_228);
        pPVar25 = this;
        if (bVar9) {
          pPVar25 = local_228;
        }
        local_1b0 = *(undefined4 *)(pPVar25 + 0x54);
        local_1ac = *(undefined4 *)(pPVar25 + 0x58);
        local_1a8 = *(undefined4 *)(pPVar25 + 0x5c);
        cVar10 = FUN_140766c00(_PlayerRegionState__GetSingleton);
        if (cVar10 != '\0') goto LAB_140733593;
        if (((local_228 == (PlayerCharacter *)0x0) || ((*(uint *)(local_228 + 200) & 0x1c0000) == 0)
            ) || ((*(uint *)(local_228 + 200) & 0x1c0000) == 0x140000)) {
          SendHUDMessage__ShowHUDMessage
                    (_LAB_14200983f_1,(byte *)0x0,(byte *)CONCAT71((int7)((ulonglong)lVar21 >> 8),1)
                     ,(bool)uVar28);
          FUN_140735700(this,0);
        }
      }
      if (local_228 != (PlayerCharacter *)0x0) {
        LOCK();
        pPVar25 = local_228 + 0x28;
        iVar11 = *(int *)pPVar25;
        *(int *)pPVar25 = *(int *)pPVar25 + -1;
        UNLOCK();
        if ((iVar11 - 1U & 0x3ff) == 0) {
          (**(code **)(*(longlong *)(local_228 + 0x20) + 8))();
        }
      }
    }
    FUN_140733d10(this);
    if ((cVar8 == '\0') || (LAB_142013e50 != '\0')) {
      FUN_14074db50(this);
    }
    lVar26 = lRam00000001430fdab0;
    if ((LAB_141fd8ac0 != '\0') &&
       (iVar11 = *(int *)(lRam00000001430fdab0 + 0x18c) - *(int *)(lRam00000001430fdab0 + 400),
       iVar11 != 0)) {
      local_1e0 = 0;
      lStack_1d8 = 0;
      local_1d0 = 0;
      FUN_140cc67e0(local_1c8);
      local_158 = &VTABLE_BSTArrayAllocatorFunctor_BSScrapArrayAllocator_;
      local_150 = &local_1e0;
      FUN_140cc6860(local_1c8,&local_158,iVar11,8);
      local_158 = &VTABLE_BSTArrayBase__IAllocatorFunctor;
      local_160 = &local_1e0;
      FUN_1407527d0(lVar26 + 0x188,&local_160);
      uVar24 = local_1c8[0];
      uVar12 = FUN_1401a2bb0(_TES__GetSingleton);
      if (uVar12 < uVar24) {
        uVar24 = uVar12;
      }
      local_218 = 0;
      local_214 = uVar24;
      if (uVar24 != 0) {
        local_188 = 0;
        lStack_180 = 0;
        local_178 = 0;
        FUN_140cc67e0(local_170);
        local_148 = &VTABLE_BSTArrayAllocatorFunctor_BSScrapArrayAllocator_;
        local_140 = &local_188;
        FUN_140cc6860(local_170,&local_148,uVar24,8);
        local_148 = &VTABLE_BSTArrayBase__IAllocatorFunctor;
        local_138 = &local_188;
        local_130 = &local_218;
        local_128 = &local_214;
        FUN_140752500(&local_1e0,&local_138);
        if (lStack_180 != 0) {
          FUN_140cc7060(&local_188);
          local_170[0] = 0;
        }
        FUN_140cc6b10(local_170);
      }
      if (lStack_1d8 != 0) {
        FUN_140cc7060(&local_1e0);
        local_1c8[0] = 0;
      }
      FUN_140cc6b10(local_1c8);
    }
    if (*(longlong *)(this + 0x60) != 0) {
      TESObjectCELL__AttachRef3DToMultiBoundOrPortalGraph(*(longlong *)(this + 0x60),this,1,0);
    }
    uVar15 = _BSShaderManager__State__GetSingleton;
    uVar19 = (**(code **)(*(longlong *)this + 0x380))(this);
    uVar28 = 1;
    pPVar25 = (PlayerCharacter *)0x0;
    FUN_1414a2990(uVar19,uVar15,1);
    lVar26 = FUN_1406ec7a0(*(undefined8 *)(this + 0xf8));
    if (lVar26 != 0) {
      uVar15 = FUN_1406ec7a0(*(undefined8 *)(this + 0xf8));
      pPVar25 = this;
      FUN_1407e1060(uVar15,p0,this);
    }
    FUN_1402c2940(this + 0x54);
    if (*(longlong *)(this + 0xf8) != 0) {
      ActorProcess__CheckForExpiredDetectionEvent();
    }
    if ((*(uint *)(this + 200) >> 0x1c) - 1 < 4) {
      if (DAT_14319bffc < fVar29) {
        DAT_14319bffc = 1.0;
        pBVar20 = (BSFaceGenAnimationData *)(**(code **)(*(longlong *)this + 0x318))(this);
        if (pBVar20 != (BSFaceGenAnimationData *)0x0) {
          BSFaceGenAnimationData__SetExpressionOverride(pBVar20,0xf,fVar29);
        }
      }
    }
    else if (0.0 < DAT_14319bffc) {
      DAT_14319bffc = 0.0;
      pBVar20 = (BSFaceGenAnimationData *)(**(code **)(*(longlong *)this + 0x318))(this);
      if (pBVar20 != (BSFaceGenAnimationData *)0x0) {
        uVar28 = 0;
        pPVar25 = (PlayerCharacter *)CONCAT71((int7)((ulonglong)pPVar25 >> 8),1);
        BSFaceGenAnimationData__Reset(pBVar20,DAT_141ad285c,true,false,false,false);
      }
    }
    cVar10 = Actor__IsSneaking(this);
    if (cVar10 != '\0') {
      FUN_140743cf0(this,p0);
    }
    if (((byte)this[0xbe4] & 2) != 0) {
      PlayerCharacter__UpdateCrosshairs(this);
      this[0xbe4] = (PlayerCharacter)((byte)this[0xbe4] & 0xfd);
    }
    cVar10 = FUN_1401bccd0(_TESDataHandler__GetSingleton);
    if (((cVar10 == '\0') && (*(int *)(_UI__GetSingleton + 0x160) == 0)) &&
       (fVar29 = _INISettingCollection__GetSingleton_1 + *(float *)(this + 0x908),
       *(float *)(this + 0x908) = fVar29, _LAB_1420142e0 <= fVar29)) {
      *(undefined4 *)(this + 0x908) = 0;
      bVar9 = Actor__IsOverEncumbered((Actor *)this);
      if (bVar9) {
        SendHUDMessage__ShowHUDMessage
                  (_LAB_142008cb8,(byte *)0x0,(byte *)CONCAT71((int7)((ulonglong)pPVar25 >> 8),1),
                   (bool)uVar28);
        *(undefined4 *)(this + 0x908) = 0;
      }
    }
    bVar9 = false;
    if (*(longlong *)(_PlayerCamera__GetSingleton + 0x28) != 0) {
      bVar9 = 8 < *(uint *)(*(longlong *)(_PlayerCamera__GetSingleton + 0x28) + 0x18);
    }
    if (bVar9) {
      (**(code **)(*(longlong *)this + 0x910))(this,p0);
      (**(code **)(*(longlong *)this + 0x918))(this,p0);
    }
    if (0.0 < *(float *)(this + 0xa18)) {
      fVar29 = *(float *)(this + 0xa18) - p0;
      if (fVar29 <= 0.0) {
        fVar29 = 0.0;
      }
      *(float *)(this + 0xa18) = fVar29;
    }
    fVar29 = _INISettingCollection__GetSingleton_1;
    if (*(longlong *)(this + 0xf8) != 0) {
      fVar30 = (float)FUN_1407f3600(_VATS__GetSingleton);
      FUN_1407133b0(*(undefined8 *)(this + 0xf8),this,fVar30 * fVar29);
    }
    fVar30 = _INISettingCollection__GetSingleton_1;
    fVar29 = *(float *)(this + 0xa20);
    if (0.0 < fVar29) {
      fVar34 = (float)FUN_1407f3600(_VATS__GetSingleton);
      fVar29 = fVar29 - fVar34 * fVar30;
      *(float *)(this + 0xa20) = fVar29;
      if (fVar29 <= 0.0) {
        *(uint *)(this + 0xcc) = *(uint *)(this + 0xcc) & 0xffffff7f;
        *(uint *)(this + 0xcc) = *(uint *)(this + 0xcc) | 0x60;
        uVar15 = BGSDefaultObjectManager__GetDefaultObject(0x51);
        ActionInput__sub(local_108,1,this,uVar15,0);
        FUN_14023a6d0(local_e0);
        local_b0 = 0;
        local_108[0] = &VTABLE_TESActionData;
        cVar10 = TESActionData__Func5(local_108);
        if (cVar10 == '\0') {
          (**(code **)(*(longlong *)(this + 0xc0) + 0xa8))(this + 0xc0,0);
        }
        *(undefined4 *)(this + 0xa20) = 0xff7fffff;
        local_108[0] = &VTABLE_BGSActionData;
        BSFixedString__Release(local_d8);
        BSFixedString__Release(local_e0);
        BGSActionData__sub(local_108);
      }
    }
    FUN_14074e7f0(this);
    lVar26 = FUN_14070dbc0(*(undefined8 *)(this + 0xf8));
    lVar21 = FUN_14070dbe0(*(undefined8 *)(this + 0xf8));
    uVar31 = FUN_1406c7260(this,lVar21,1);
    uVar32 = FUN_1406c7260(this,lVar26,0);
    FUN_140921ed0(uVar32,uVar31,DAT_14319b7e5,lVar26 != lVar21);
    DAT_14319b7e5 = 0;
  }
  else {
LAB_140733ad2:
    FUN_14074d450(this,p0);
  }
  if (cVar8 != '\0') {
    FUN_140750a30(p0);
  }
LAB_140733aed:
  *(undefined4 *)(lVar4 + 0x768) = local_210;
  return;
}


