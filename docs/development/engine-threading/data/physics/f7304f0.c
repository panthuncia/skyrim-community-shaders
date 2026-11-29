===== d 0x1407304f0

/* WARNING: Globals starting with '_' overlap smaller symbols at the same address */

char FUN_1407304f0(Actor *param_1)

{
  int *piVar1;
  TESObjectREFR *pTVar2;
  longlong *plVar3;
  Actor *pAVar4;
  uint *puVar5;
  int iVar6;
  TESObjectCELL *this;
  longlong *plVar7;
  bool bVar8;
  char cVar9;
  char cVar10;
  undefined1 uVar11;
  undefined4 uVar12;
  undefined4 uVar13;
  longlong lVar14;
  longlong lVar15;
  TESObjectREFR *this_00;
  undefined8 uVar16;
  longlong lVar17;
  TESObjectREFR *pTVar18;
  TESObjectREFR *pTVar19;
  BGSLocation *pBVar20;
  longlong unaff_GS_OFFSET;
  bool bVar21;
  char local_res18;
  undefined4 local_res20 [2];
  TESObjectREFR *local_f8;
  longlong local_f0;
  BGSLocation *local_e8;
  longlong local_e0;
  undefined4 local_d8;
  undefined4 local_d4;
  undefined4 local_d0;
  undefined4 local_cc;
  undefined4 local_c8;
  longlong *local_c0;
  longlong local_b8;
  longlong local_b0;
  longlong local_a8;
  longlong local_a0;
  undefined4 local_98;
  undefined4 local_94;
  undefined4 local_90;
  undefined4 local_88;
  undefined4 local_84;
  undefined4 local_80;
  undefined4 local_78;
  undefined4 local_74;
  undefined4 local_70;
  undefined4 local_68;
  undefined4 local_64;
  undefined4 local_60;
  undefined8 local_58;
  
  local_58 = 0xfffffffffffffffe;
  lVar15 = *(longlong *)(*(longlong *)(unaff_GS_OFFSET + 0x58) + (ulonglong)_tlsIndex * 8);
  local_c8 = *(undefined4 *)(lVar15 + 0x768);
  *(undefined4 *)(lVar15 + 0x768) = 0x69;
  cVar10 = '\0';
  local_res18 = '\0';
  local_a8 = 0;
  local_b0 = lVar15;
  if ((((byte)param_1[0xbe4] & 0x40) != 0) && (cVar9 = Actor__IsOnMount(), cVar9 == '\0')) {
    if (*(int *)(param_1 + 0x728) == 0) {
      if (*(longlong *)(param_1 + 0x720) != 0) {
        local_a8 = *(longlong *)(*(longlong *)(param_1 + 0x720) + 0x60);
      }
      FUN_140747e00(param_1,0);
    }
    else {
      FUN_140747530(param_1);
    }
    param_1[0xbe4] = (Actor)((byte)param_1[0xbe4] & 0xbf);
    ProcessLists__StopCombatAndAlarmOnActor(_ProcessLists__GetSingleton,param_1,false);
  }
  if (param_1[0x68a] == (Actor)0x0) goto LAB_140730f6c;
  pAVar4 = param_1 + 0x684;
  local_res20[0] = *(undefined4 *)pAVar4;
  bVar21 = false;
  cVar10 = Actor__IsOnFlyingMount(param_1);
  if (cVar10 != '\0') {
    local_e0 = 0;
    FUN_1401795f0(local_res20,&local_e0);
    lVar15 = local_e0;
    lVar17 = local_e0;
    if (local_e0 != 0) {
      lVar14 = FUN_1402fba50(local_e0,0);
      lVar17 = lVar15;
      if ((lVar14 != 0) && (lVar15 != lVar14)) {
        LOCK();
        *(int *)(lVar14 + 0x28) = *(int *)(lVar14 + 0x28) + 1;
        UNLOCK();
        lVar17 = lVar14;
        local_e0 = lVar14;
        if (lVar15 != 0) {
          LOCK();
          piVar1 = (int *)(lVar15 + 0x28);
          iVar6 = *piVar1;
          *piVar1 = *piVar1 + -1;
          UNLOCK();
          if ((iVar6 - 1U & 0x3ff) == 0) {
            (**(code **)(*(longlong *)(lVar15 + 0x20) + 8))();
            lVar17 = local_e0;
          }
        }
      }
      lVar15 = TESObjectREFR__GetWorldSpace(lVar17);
      lVar14 = TESObjectREFR__GetWorldSpace(param_1);
      bVar21 = lVar15 == lVar14;
    }
    if (lVar17 != 0) {
      LOCK();
      piVar1 = (int *)(lVar17 + 0x28);
      iVar6 = *piVar1;
      *piVar1 = *piVar1 + -1;
      UNLOCK();
      if ((iVar6 - 1U & 0x3ff) == 0) {
        (**(code **)(*(longlong *)(lVar17 + 0x20) + 8))();
      }
    }
    if ((bVar21) && (LAB_142014128 != '\0')) {
      local_f0 = 0;
      FUN_1401795f0(pAVar4,&local_f0);
      lVar15 = local_f0;
      lVar14 = FUN_1402fba50(local_f0,0);
      lVar17 = lVar15;
      if ((lVar14 != 0) && (lVar15 != lVar14)) {
        LOCK();
        *(int *)(lVar14 + 0x28) = *(int *)(lVar14 + 0x28) + 1;
        UNLOCK();
        lVar17 = lVar14;
        local_f0 = lVar14;
        if (lVar15 != 0) {
          LOCK();
          piVar1 = (int *)(lVar15 + 0x28);
          iVar6 = *piVar1;
          *piVar1 = *piVar1 + -1;
          UNLOCK();
          if ((iVar6 - 1U & 0x3ff) == 0) {
            (**(code **)(*(longlong *)(lVar15 + 0x20) + 8))();
            lVar17 = local_f0;
          }
        }
      }
      local_c0 = (longlong *)0x0;
      Actor__GetMount(_PlayerCharacter__GetSingleton,(undefined *)&local_c0);
      if (((*(uint *)(local_c0 + 0x19) & 0x1c0000) == 0) ||
         ((*(uint *)(local_c0 + 0x19) & 0x1c0000) == 0x140000)) {
        (**(code **)(*local_c0 + 0x6f0))();
      }
      else {
        (**(code **)(*local_c0 + 0x728))();
        FUN_14074fe60(lVar17 + 0x54,0);
      }
      if (local_c0 != (longlong *)0x0) {
        LOCK();
        plVar7 = local_c0 + 5;
        lVar15 = *plVar7;
        *(int *)plVar7 = (int)*plVar7 + -1;
        UNLOCK();
        lVar17 = local_f0;
        if (((int)lVar15 - 1U & 0x3ff) == 0) {
          (**(code **)(local_c0[4] + 8))();
          lVar17 = local_f0;
        }
      }
      if (lVar17 != 0) {
        LOCK();
        piVar1 = (int *)(lVar17 + 0x28);
        iVar6 = *piVar1;
        *piVar1 = *piVar1 + -1;
        UNLOCK();
        if ((iVar6 - 1U & 0x3ff) == 0) {
          (**(code **)(*(longlong *)(lVar17 + 0x20) + 8))();
        }
      }
      cVar10 = '\0';
      lVar15 = local_b0;
      goto LAB_140730f6c;
    }
  }
  param_1[0xbe4] = (Actor)((byte)param_1[0xbe4] | 1);
  FUN_140649610();
  FUN_14091f420();
  cVar10 = Actor__IsOnMount(_PlayerCharacter__GetSingleton);
  if (cVar10 == '\0') {
    Actor__StopInteractingQuick(_PlayerCharacter__GetSingleton,true);
  }
  bVar8 = false;
  pBVar20 = (BGSLocation *)0x0;
  local_e8 = (BGSLocation *)0x0;
  local_f8 = (TESObjectREFR *)0x0;
  FUN_1401795f0(pAVar4,&local_f8);
  pTVar19 = local_f8;
  uVar11 = 0;
  if (local_f8 == (TESObjectREFR *)0x0) {
    if (*(longlong *)(param_1 + 0x648) == 0) {
      this = *(TESObjectCELL **)(param_1 + 0x650);
      if (this != (TESObjectCELL *)0x0) {
        if (*(TESObjectCELL **)(param_1 + 0x60) == this) goto LAB_140730a2b;
        pBVar20 = TESObjectCELL__GetLocation(this);
        local_e8 = pBVar20;
        FUN_1401a1150(1,pBVar20,1);
      }
    }
    else {
      pAVar4 = param_1 + 0x658;
      cVar10 = FUN_140307390(*(longlong *)(param_1 + 0x648),pAVar4);
      if (cVar10 == '\0') {
        *(float *)pAVar4 = (float)((int)*(short *)(*(longlong *)(param_1 + 0x648) + 0xa4) << 0xc);
        *(float *)(param_1 + 0x65c) =
             (float)((int)*(short *)(*(longlong *)(param_1 + 0x648) + 0xa6) << 0xc);
      }
      lVar15 = TESObjectREFR__GetWorldSpace(param_1);
      if ((lVar15 != *(longlong *)(param_1 + 0x648)) ||
         (DAT_1417a8104 <
          SQRT((*(float *)(param_1 + 0x54) - *(float *)pAVar4) *
               (*(float *)(param_1 + 0x54) - *(float *)pAVar4) +
               (*(float *)(param_1 + 0x58) - *(float *)(param_1 + 0x65c)) *
               (*(float *)(param_1 + 0x58) - *(float *)(param_1 + 0x65c))))) {
        local_e8 = (BGSLocation *)
                   TESWorldSpace__GetLocationFromPosition(*(longlong *)(param_1 + 0x648),pAVar4);
        lVar15 = TESWorldSpace__GetCellByPosition(*(undefined8 *)(param_1 + 0x648),pAVar4);
        if (lVar15 != 0) {
          if ((*(byte *)(lVar15 + 0x40) & 1) == 0) {
            uVar16 = *(undefined8 *)(lVar15 + 0x128);
          }
          else {
            uVar16 = 0;
          }
          uVar12 = FUN_1402b69d0(lVar15);
          uVar13 = FUN_1402b69b0(lVar15);
          uVar11 = FUN_1401a5490(_TES__GetSingleton,uVar16,uVar13,uVar12);
        }
        if (bVar21) {
          FUN_14074fe00(pAVar4);
        }
        pBVar20 = local_e8;
        FUN_1401a1150(1,local_e8,uVar11);
        goto LAB_140730a39;
      }
LAB_140730a2b:
      bVar8 = true;
      DAT_1420f6a47 = 1;
      pBVar20 = (BGSLocation *)0x0;
    }
LAB_140730a36:
    uVar11 = 0;
  }
  else {
    pBVar20 = TESObjectREFR__GetCurrentLocation(local_f8);
    local_e8 = pBVar20;
    this_00 = (TESObjectREFR *)FUN_1402fba50(pTVar19,0);
    pTVar18 = pTVar19;
    if (this_00 != (TESObjectREFR *)0x0) {
      if (pTVar19 != this_00) {
        LOCK();
        *(int *)(this_00 + 0x28) = *(int *)(this_00 + 0x28) + 1;
        UNLOCK();
        pTVar18 = this_00;
        local_f8 = this_00;
        if (pTVar19 != (TESObjectREFR *)0x0) {
          LOCK();
          pTVar2 = pTVar19 + 0x28;
          iVar6 = *(int *)pTVar2;
          *(int *)pTVar2 = *(int *)pTVar2 + -1;
          UNLOCK();
          if ((iVar6 - 1U & 0x3ff) == 0) {
            (**(code **)(*(longlong *)(pTVar19 + 0x20) + 8))();
            pTVar18 = local_f8;
          }
        }
      }
      if (pBVar20 == (BGSLocation *)0x0) {
        pBVar20 = TESObjectREFR__GetCurrentLocation(this_00);
        local_e8 = pBVar20;
      }
    }
    if (bVar21) {
      FUN_14074fe00(pTVar18 + 0x54);
    }
    lVar15 = *(longlong *)(pTVar18 + 0x60);
    pTVar19 = pTVar18;
    if (lVar15 == 0) goto LAB_140730a36;
    if ((*(byte *)(lVar15 + 0x40) & 1) == 0) {
      uVar16 = *(undefined8 *)(lVar15 + 0x128);
    }
    else {
      uVar16 = 0;
    }
    uVar12 = FUN_1402b69d0(lVar15);
    uVar13 = FUN_1402b69b0(lVar15);
    uVar11 = FUN_1401a5490(_TES__GetSingleton,uVar16,uVar13,uVar12);
  }
LAB_140730a39:
  FUN_140533ec0(_BGSStoryTeller__GetSingleton);
  local_d8 = 0;
  FUN_14075ac00(param_1 + 0x388,&local_d8);
  DAT_142032dfc = 0;
  DAT_14332a284 = 0;
  DAT_142032dfd = 1;
  plVar7 = *(longlong **)(param_1 + 0x9d0);
  if (plVar7 != (longlong *)0x0) {
    *(undefined8 *)(param_1 + 0x9d0) = 0;
    LOCK();
    plVar3 = plVar7 + 1;
    lVar15 = *plVar3;
    *(int *)plVar3 = (int)*plVar3 + -1;
    UNLOCK();
    pTVar19 = local_f8;
    if ((int)lVar15 == 1) {
      (**(code **)(*plVar7 + 8))();
      pTVar19 = local_f8;
    }
  }
  if (pTVar19 == (TESObjectREFR *)0x0) {
LAB_140730b40:
    if (*(longlong *)(param_1 + 0x648) == 0) {
      pBVar20 = local_e8;
      if (*(longlong *)(param_1 + 0x650) != 0) {
        local_98 = *(undefined4 *)(param_1 + 0x664);
        local_94 = *(undefined4 *)(param_1 + 0x668);
        local_90 = *(undefined4 *)(param_1 + 0x66c);
        local_88 = *(undefined4 *)(param_1 + 0x658);
        local_84 = *(undefined4 *)(param_1 + 0x65c);
        local_80 = *(undefined4 *)(param_1 + 0x660);
        FUN_14074c0d0(param_1,&local_88,&local_98,*(longlong *)(param_1 + 0x650),param_1[0x688]);
        pBVar20 = TESObjectCELL__GetLocation(*(TESObjectCELL **)(param_1 + 0x650));
        goto LAB_140730c45;
      }
    }
    else {
      local_78 = *(undefined4 *)(param_1 + 0x664);
      local_74 = *(undefined4 *)(param_1 + 0x668);
      local_70 = *(undefined4 *)(param_1 + 0x66c);
      local_68 = *(undefined4 *)(param_1 + 0x658);
      local_64 = *(undefined4 *)(param_1 + 0x65c);
      local_60 = *(undefined4 *)(param_1 + 0x660);
      FUN_14074c890(param_1,&local_68,&local_78,*(longlong *)(param_1 + 0x648),param_1[0x688]);
      pBVar20 = (BGSLocation *)
                TESWorldSpace__GetLocationFromPosition
                          (*(undefined8 *)(param_1 + 0x648),param_1 + 0x658);
LAB_140730c45:
      if (*(code **)(param_1 + 0x670) != (code *)0x0) {
        (**(code **)(param_1 + 0x670))(*(undefined8 *)(param_1 + 0x678));
      }
      local_res18 = '\x01';
    }
    local_b8 = 0;
    FUN_1401795f0(param_1 + 0x680,&local_b8);
    lVar15 = local_b8;
    if ((local_b8 != 0) && (cVar10 = FUN_1402f9440(local_b8), cVar10 != '\0')) {
      local_d4 = *(undefined4 *)(param_1 + 0x680);
      FUN_1407144a0(*(undefined8 *)(param_1 + 0xf8),param_1,&local_d4);
      cVar10 = FUN_1407128c0(*(undefined8 *)(param_1 + 0xf8),param_1);
      if (cVar10 != '\0') {
        uVar12 = FUN_140712880(*(undefined8 *)(param_1 + 0xf8));
        FUN_140666080(param_1,lVar15,uVar12);
      }
    }
    cVar10 = local_res18;
    if (lVar15 != 0) {
      LOCK();
      piVar1 = (int *)(lVar15 + 0x28);
      iVar6 = *piVar1;
      *piVar1 = *piVar1 + -1;
      UNLOCK();
      pTVar19 = local_f8;
      if ((iVar6 - 1U & 0x3ff) == 0) {
        (**(code **)(*(longlong *)(lVar15 + 0x20) + 8))();
        pTVar19 = local_f8;
      }
    }
  }
  else {
    lVar15 = (**(code **)(*(longlong *)_PlayerCharacter__GetSingleton + 0x380))();
    if (lVar15 == 0) {
      uVar16 = TESObjectREFR__GetWorldSpace(pTVar19);
      *(undefined8 *)(param_1 + 0x648) = uVar16;
      *(undefined4 *)(param_1 + 0x658) = *(undefined4 *)(pTVar19 + 0x54);
      *(undefined4 *)(param_1 + 0x65c) = *(undefined4 *)(pTVar19 + 0x58);
      *(undefined4 *)(param_1 + 0x660) = *(undefined4 *)(pTVar19 + 0x5c);
      *(undefined4 *)(param_1 + 0x664) = *(undefined4 *)(pTVar19 + 0x48);
      *(undefined4 *)(param_1 + 0x668) = *(undefined4 *)(pTVar19 + 0x4c);
      *(undefined4 *)(param_1 + 0x66c) = *(undefined4 *)(pTVar19 + 0x50);
      param_1[0x688] = (Actor)0x1;
      FUN_1401a1150(1,pBVar20,uVar11);
      goto LAB_140730b40;
    }
    FUN_140731a60(_PlayerCharacter__GetSingleton,pTVar19,param_1[0x689]);
    pBVar20 = local_e8;
    cVar10 = '\x01';
  }
  FUN_1406e1f90(*(undefined8 *)(param_1 + 0xf8));
  FUN_140767ee0(_ProcessLists__GetSingleton);
  FUN_140532cc0(_BGSStoryTeller__GetSingleton);
  cVar9 = FUN_14076b510(_ProcessLists__GetSingleton);
  while (cVar9 != '\0') {
    FUN_14076aac0(_ProcessLists__GetSingleton);
    Sleep(10);
    cVar9 = FUN_14076b510(_ProcessLists__GetSingleton);
  }
  param_1[0xbe4] = (Actor)((byte)param_1[0xbe4] & 0xfe);
  local_d0 = 3;
  FUN_14075ac00(param_1 + 0x388,&local_d0);
  if (DAT_143138e90 != 0) {
    FUN_140bcafd0();
  }
  FUN_140e01800(_LAB_143275df0,5);
  if (DAT_143138e90 != 0) {
    FUN_140bcb0c0();
  }
  FUN_140533010(_BGSStoryTeller__GetSingleton,0);
  local_cc = 4;
  FUN_14075ac00(param_1 + 0x388,&local_cc);
  if ((char)param_1[0xbe4] < '\0') {
    lVar15 = FUN_140400730(param_1);
    if (lVar15 != 0) {
      *(undefined1 *)(lVar15 + 0x38) = 1;
    }
    FUN_14019c0f0(_TES__GetSingleton,_LAB_14202c6c0);
    FUN_140612d70(_BGSSaveLoadManager__GetSingleton,0xf0000040);
    param_1[0xbe4] = (Actor)((byte)param_1[0xbe4] & 0x7f);
  }
  if (bVar8) {
    DAT_1420f6a47 = 0;
  }
  uVar11 = 1;
  uVar16 = 0;
  FUN_1401a1150(0,pBVar20,0);
  FUN_1401a2c90(_TES__GetSingleton);
  if (((pTVar19 != (TESObjectREFR *)0x0) && (param_1[0x689] != (Actor)0x0)) &&
     (LAB_1420191e8 != '\0')) {
    SendHUDMessage__ShowHUDMessage
              (_LAB_14200911f_1,(byte *)0x0,(byte *)CONCAT71((int7)((ulonglong)uVar16 >> 8),1),
               (bool)uVar11);
  }
  *(undefined8 *)(param_1 + 0x648) = 0;
  *(undefined8 *)(param_1 + 0x650) = 0;
  *(undefined4 *)(param_1 + 0x658) = _NiPoint3__Zero;
  *(undefined4 *)(param_1 + 0x65c) = uRam0000000143272c9c;
  *(undefined4 *)(param_1 + 0x660) = uRam0000000143272ca0;
  *(undefined4 *)(param_1 + 0x664) = _NiPoint3__Zero;
  *(undefined4 *)(param_1 + 0x668) = uRam0000000143272c9c;
  *(undefined4 *)(param_1 + 0x66c) = uRam0000000143272ca0;
  *(undefined8 *)(param_1 + 0x670) = 0;
  *(undefined8 *)(param_1 + 0x678) = 0;
  *(undefined4 *)(param_1 + 0x680) = _gNullHandle;
  *(undefined4 *)(param_1 + 0x684) = _gNullHandle;
  *(undefined2 *)(param_1 + 0x688) = 0x100;
  param_1[0x68a] = (Actor)0x0;
  puVar5 = (uint *)(*(longlong *)(_TES__GetSingleton + 0x100) + 0x1dc);
  *puVar5 = *puVar5 | 0x100;
  FUN_1401694d0(param_1 + 0x70);
  lVar15 = local_b0;
  if (pTVar19 != (TESObjectREFR *)0x0) {
    LOCK();
    pTVar18 = pTVar19 + 0x28;
    iVar6 = *(int *)pTVar18;
    *(int *)pTVar18 = *(int *)pTVar18 + -1;
    UNLOCK();
    if ((iVar6 - 1U & 0x3ff) == 0) {
      (**(code **)(*(longlong *)(pTVar19 + 0x20) + 8))();
      lVar15 = local_b0;
    }
  }
LAB_140730f6c:
  if (local_a8 != 0) {
    FUN_14076e900(_ProcessLists__GetSingleton,local_a8,local_a8,0);
  }
  if (cVar10 != '\0') {
    if ((*(uint *)(_BGSSaveLoadGame__GetSingleton + 0x340) >> 1 & 1) == 0) {
      *(undefined4 *)(param_1 + 0x8ec) = 0;
      param_1[0xbe1] = (Actor)((byte)param_1[0xbe1] & 0xfb | 0x10);
      FUN_14076b530(_ProcessLists__GetSingleton);
    }
    FUN_140525670(_TESWaterSystem__GetSingleton,0,gFloatMaximum);
    pAVar4 = _PlayerCharacter__GetSingleton;
    local_a0 = 0;
    FUN_1401795f0(_PlayerCharacter__GetSingleton + 0x92c,&local_a0);
    lVar17 = local_a0;
    if (local_a0 != 0) {
      FUN_140738b50(pAVar4,local_a0,*(longlong *)(pAVar4 + 0x930),0);
    }
    pAVar4[0xbe0] = (Actor)((byte)pAVar4[0xbe0] | 0x80);
    if (lVar17 != 0) {
      LOCK();
      piVar1 = (int *)(lVar17 + 0x28);
      iVar6 = *piVar1;
      *piVar1 = *piVar1 + -1;
      UNLOCK();
      if ((iVar6 - 1U & 0x3ff) == 0) {
        (**(code **)(*(longlong *)(lVar17 + 0x20) + 8))();
      }
    }
  }
  *(undefined4 *)(lVar15 + 0x768) = local_c8;
  return cVar10;
}


