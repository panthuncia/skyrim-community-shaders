===== d 0x140645ea0

/* WARNING: Globals starting with '_' overlap smaller symbols at the same address */

void Main__Update(longlong param_1,undefined8 param_2,undefined8 param_3,undefined8 param_4)

{
  longlong *plVar1;
  longlong *plVar2;
  longlong *plVar3;
  longlong *plVar4;
  longlong lVar5;
  undefined4 uVar6;
  undefined4 uVar7;
  char cVar8;
  char cVar9;
  SHORT SVar10;
  int iVar11;
  BSWin32SystemUtility *pBVar12;
  code *pcVar13;
  undefined8 uVar14;
  TESObjectCELL *pTVar15;
  undefined8 uVar16;
  longlong lVar17;
  ScrapHeap *pSVar18;
  longlong *plVar19;
  longlong *plVar20;
  undefined4 *puVar21;
  longlong *plVar22;
  undefined1 p2;
  longlong unaff_GS_OFFSET;
  undefined4 uVar23;
  undefined1 local_100 [8];
  undefined4 local_f8;
  undefined4 local_f4;
  longlong *local_f0;
  undefined1 local_c0 [144];
  undefined8 local_30;
  
  local_30 = 0xfffffffffffffffe;
  FUN_140cfd280(_BSThreadStagesManager__GetSingleton);
  SVar10 = GetAsyncKeyState(9);
  if ((SVar10 < 0) && (SVar10 = GetAsyncKeyState(0x12), SVar10 < 0)) {
    return;
  }
  FUN_1407304f0(_PlayerCharacter__GetSingleton);
  FUN_140649d40();
  FUN_1401ff6a0(_BGSDynamicPersistenceManager__GetSingleton);
  FUN_140e88620(*DAT_1420f8928);
  FUN_1406130b0(_BGSSaveLoadManager__GetSingleton);
  FUN_140e88630(*DAT_1420f8928,0);
  pBVar12 = BSWin32SystemUtility__GetSingleton();
  FUN_14152cc30(pBVar12);
  FUN_140d0af40();
  FUN_1406d1f90(1);
  iVar11 = *(int *)(_UI__GetSingleton + 0x160);
  gIsInMenuMode1 = iVar11 != 0;
  if ((iVar11 == 0) && (*(char *)(param_1 + 0x16) == '\0')) {
    cVar9 = '\x01';
  }
  else {
    cVar9 = '\0';
  }
  if ((LAB_142012520 != '\0') &&
     ((iVar11 == 0 ||
      ((((cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x110),
         cVar8 == '\0' &&
         (cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x118),
         cVar8 == '\0')) &&
        (cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x160),
        cVar8 == '\0')) &&
       (((cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x128),
         cVar8 == '\0' &&
         (cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0xa8),
         cVar8 == '\0')) &&
        (cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0xe8),
        cVar8 == '\0')))))))) {
    iVar11 = (**(code **)(*_LAB_143275df0 + 0x80))();
    if (iVar11 == 0) {
      if (gIsInMenuMode1 == '\0') {
        if ((*(longlong *)(_TES__GetSingleton + 0xc0) == 0) ||
           (cVar8 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x98),
           cVar8 != '\0')) goto LAB_1406460bd;
        FUN_140629470();
      }
      else {
        FUN_140629470();
      }
    }
    else {
LAB_1406460bd:
      FUN_140629440();
    }
  }
  if (cVar9 != '\0') {
    DAT_142033180 = DAT_142033180 ^ 1;
  }
  if ((gIsInMenuMode1 == '\0') && (*(char *)(param_1 + 0x16) == '\0')) {
    (**(code **)(*_Main__WorldRootNode + 0x200))
              (_Main__WorldRootNode,_INISettingCollection__GetSingleton_1);
    FUN_140633250(_Calendar__GetSingleton,_INISettingCollection__GetSingleton_1);
    BGSImpactManager__sub(_BGSImpactManager__GetSingleton,_GameSettingCollection__GetSingleton_2);
  }
  if (cVar9 != '\0') {
    _gUnknownElapsedTime = _gUnknownElapsedTime + _INISettingCollection__GetSingleton_1;
    FUN_1405fc260();
    JobListManager__StartFrameJobs();
  }
  FUN_1406474c0(param_1);
  if ((gIsInMenuMode1 == '\0') && (*(char *)(param_1 + 0x16) == '\0')) {
    uVar16 = 0;
  }
  else {
    uVar16 = CONCAT71((int7)((ulonglong)param_3 >> 8),1);
  }
  FUN_140437d40(_BSTreeManager__GetSingleton,*DAT_14338c8a0,uVar16);
  if (cVar9 != '\0') {
    WaitForJobTask(0,0x18);
    FUN_1407e30c0(_Projectile__Manager__GetSingleton);
    FUN_1407d86f0(DAT_1431877a8);
    FUN_1405ca990(_LAB_143169c70);
  }
  cVar8 = FUN_140fa37b0(_UI__GetSingleton);
  iVar11 = 0;
  if (cVar8 == '\0') {
    FUN_14029e9f0();
    FUN_141482ba0(_ImageSpaceManager__GetSingleton);
    if (cVar9 != '\0') {
      DAT_1430fdb90 = DAT_1430fdb90 + _INISettingCollection__GetSingleton_1;
    }
    plVar22 = (longlong *)(_TES__GetSingleton + 0x108);
    while (plVar22 != (longlong *)0x0) {
      plVar1 = (longlong *)*plVar22;
      if (plVar1 == (longlong *)0x0) {
LAB_140646302:
        plVar22 = (longlong *)plVar22[1];
      }
      else {
        cVar8 = (**(code **)(*plVar1 + 0x128))(plVar1);
        if (cVar8 == '\0') {
          if (DAT_141fd87f0 != '\0') {
            (**(code **)(*plVar1 + 0x130))(plVar1);
          }
          goto LAB_140646302;
        }
        LOCK();
        *(int *)(plVar1 + 1) = (int)plVar1[1] + 1;
        UNLOCK();
        plVar2 = (longlong *)plVar22[1];
        plVar19 = plVar22;
        plVar20 = plVar22;
        local_f0 = plVar1;
        if (plVar2 != (longlong *)0x0) goto LAB_140646260;
        plVar4 = plVar22;
        plVar3 = (longlong *)*plVar22;
        while (plVar19 = plVar4, plVar3 != (longlong *)0x0) {
LAB_140646260:
          if ((longlong *)*plVar19 == plVar1) {
            if (plVar19 == plVar22) {
              if (plVar2 == (longlong *)0x0) {
                plVar2 = (longlong *)*plVar22;
                if (plVar2 != (longlong *)0x0) {
                  *plVar22 = 0;
                  LOCK();
                  plVar20 = plVar2 + 1;
                  lVar17 = *plVar20;
                  *(int *)plVar20 = (int)*plVar20 + -1;
                  UNLOCK();
                  if ((int)lVar17 == 1) {
                    (**(code **)(*plVar2 + 8))();
                  }
                }
                break;
              }
              plVar22[1] = plVar2[1];
              FUN_14029fb90(plVar22,plVar2);
              plVar2[1] = 0;
              plVar19 = plVar2;
            }
            else {
              plVar20[1] = plVar19[1];
              plVar19[1] = 0;
            }
            FUN_14029fbe0(plVar19);
            break;
          }
          plVar4 = (longlong *)plVar19[1];
          plVar20 = plVar19;
          plVar3 = plVar4;
        }
        LOCK();
        plVar2 = plVar1 + 1;
        lVar17 = *plVar2;
        *(int *)plVar2 = (int)*plVar2 + -1;
        UNLOCK();
        if ((int)lVar17 == 1) {
          (**(code **)(*plVar1 + 8))(plVar1);
        }
      }
    }
    FUN_141482c90(_ImageSpaceManager__GetSingleton);
  }
  _lpExistingFileName = _lpExistingFileName + 1;
  DAT_1431994c4 = 0;
  if (gIsInMenuMode1 == '\0') {
    DAT_142032e50 = DAT_142032e50 + 1;
  }
  puVar21 = (undefined4 *)0x142033080;
  pcVar13 = DAT_14332a308;
  do {
    if (pcVar13 == (code *)0x0) {
      uVar23 = 0;
    }
    else {
      uVar23 = (*pcVar13)(iVar11);
      pcVar13 = DAT_14332a308;
    }
    p2 = (undefined1)param_4;
    *puVar21 = uVar23;
    iVar11 = iVar11 + 1;
    puVar21 = puVar21 + 1;
  } while (iVar11 < 4);
  DAT_142033090 = DAT_142033090 + DAT_142033084;
  if (cVar9 == '\0') {
    _LAB_14328dfc0 = 0;
    DAT_14328cd99 = cVar9;
    UpdateTimeManager(param_1);
    if (DAT_1431872b1 != '\0') {
      FUN_140533010(_BGSStoryTeller__GetSingleton,0);
      SkyrimVM__ProcessRegisteredUpdates(_SkyrimVM__GetSingleton,0);
      SkyrimVM__ProcessExtraTasklet(_SkyrimVM__GetSingleton,0);
    }
    FUN_140248550();
    FUN_140a4df00(DAT_143169748);
    BSInputDeviceManager__PollInputDevices(_BSInputDeviceManager__GetSingleton,fRam00000001431cc28c)
    ;
    FUN_140ccd0d0(local_c0);
    if (iRam00000001435f11d0 != 2) {
      Memory__static_ctor(0x1435f11e0,0x1435f11d0);
    }
    FUN_140cc3350(0x1435f11e0,local_c0);
    FUN_140e88620(*DAT_1420f8928);
    FUN_140e886f0(*DAT_1420f8928);
    FUN_140e014e0(_LAB_143275df0);
    FUN_140e88630(*DAT_1420f8928,0);
    FUN_140e88700(*DAT_1420f8928,1);
    FUN_1407c3a90(_AnimationObjects__GetSingleton,1);
    FUN_140ccd120(local_c0);
    FUN_14083cb20(_CombatManager__GetSingleton);
  }
  if (_gSceneComplexCounter == 0) {
    lVar17 = FUN_14019d200(_TES__GetSingleton);
    if (lVar17 != 0) {
      uVar14 = FUN_14019d200(_TES__GetSingleton);
      lVar17 = FUN_140307a70(uVar14);
      if (lVar17 != 0) {
        _DAT_142032df0 = _LAB_142012af0;
        _DAT_142032df4 = _LAB_142012b08;
        _DAT_142032df8 = _LAB_142012b20;
        goto LAB_1406465c1;
      }
    }
    if (((_PlayerCharacter__GetSingleton == (longlong *)0x0) ||
        (_PlayerCharacter__GetSingleton[0xc] == 0)) ||
       ((*(byte *)(_PlayerCharacter__GetSingleton[0xc] + 0x40) & 1) == 0)) {
      _DAT_142032df0 = 0x3f800000;
      _DAT_142032df4 = 0x3f800000;
      _DAT_142032df8 = 0x3f800000;
    }
    else {
      _DAT_142032df0 = _LAB_142012b38;
      _DAT_142032df4 = _LAB_142012b50;
      _DAT_142032df8 = _LAB_142012b68;
    }
  }
  else {
    _DAT_142032df0 = _LAB_142012aa8;
    _DAT_142032df4 = _LAB_142012ac0;
    _DAT_142032df8 = _LAB_142012ad8;
  }
LAB_1406465c1:
  if (cVar9 != '\0') {
    FUN_140247160(_ScreenSplatter__GetSingleton);
  }
  FUN_140772290(_ProcessLists__GetSingleton,_INISettingCollection__GetSingleton_1);
  if (gIsInMenuMode1 != '\0') {
    FUN_14063bf10(_GarbageCollector__GetSingleton);
    FUN_140d27bf0();
  }
  if (DAT_14328cc78 != '\0') {
    DAT_14328cc78 = '\0';
    SendHUDMessage__ShowHUDMessage
              ((SendHUDMessage *)&LAB_1418967b0,(byte *)0x0,
               (byte *)CONCAT71((int7)((ulonglong)uVar16 >> 8),1),(bool)p2);
  }
  if ((gIsInMenuMode1 == '\0') && (*(char *)(param_1 + 0x16) == '\0')) {
    if ((*(TESWorldSpace **)(_TES__GetSingleton + 0x148) != (TESWorldSpace *)0x0) &&
       (pTVar15 = TESWorldSpace__GetSkyCell(*(TESWorldSpace **)(_TES__GetSingleton + 0x148)),
       pTVar15 != (TESObjectCELL *)0x0)) {
      FUN_1402b9810(pTVar15);
    }
    FUN_140767ee0(_ProcessLists__GetSingleton);
    FUN_1407685b0(_ProcessLists__GetSingleton);
    FUN_14076aac0(_ProcessLists__GetSingleton);
    FUN_14076b220(_ProcessLists__GetSingleton);
    FUN_14076b360(_ProcessLists__GetSingleton);
  }
  FUN_140646c40(param_1);
  if ((gIsInMenuMode1 == '\0') && (*(char *)(param_1 + 0x16) == '\0')) {
    uVar16 = FUN_14074b130(_PlayerCharacter__GetSingleton);
    FUN_14019b0b0(_TES__GetSingleton,uVar16,1);
  }
  SetJobTaskEvent(1);
  SetJobTaskEvent(2);
  SetJobTaskEvent(3);
  BGSDecalManager__sub(_BGSDecalManager__GetSingleton);
  SetJobTaskEvent(4);
  uVar7 = _DAT_14203302c;
  uVar6 = _LAB_142033025_3;
  uVar23 = uRam0000000142033024;
  lVar17 = _Main__WorldRootNode[0x25];
  *(undefined4 *)(lVar17 + 0x174) = _LAB_14203301f_1;
  *(undefined4 *)(lVar17 + 0x178) = uVar23;
  *(undefined4 *)(lVar17 + 0x17c) = uVar6;
  *(undefined4 *)(lVar17 + 0x180) = uVar7;
  lVar17 = FUN_1414cafd0();
  *(longlong **)(lVar17 + 0x28) = _Main__WorldRootNode;
  FUN_1414cb5e0(*(undefined4 *)(_PlayerCamera__GetSingleton + 0x13c));
  cVar8 = FUN_1405fc020(1);
  if (cVar8 != '\0') {
    WaitForJobTask(0,1);
  }
  if (((gIsInMenuMode1 == '\0') || (DAT_1431872b0 != '\0')) &&
     (*(char *)(_Main__GetSingleton + 0x16) == '\0')) {
    FUN_140772150(_ProcessLists__GetSingleton,_INISettingCollection__GetSingleton_1);
    FUN_1407e37e0(_Projectile__Manager__GetSingleton);
    FUN_14019c3e0(_TES__GetSingleton);
  }
  lVar17 = *(longlong *)(*(longlong *)(unaff_GS_OFFSET + 0x58) + (ulonglong)_tlsIndex * 8);
  uVar23 = *(undefined4 *)(lVar17 + 0x768);
  *(undefined4 *)(lVar17 + 0x768) = 0x20;
  lVar5 = _Main__WorldRootNode[0x25];
  local_f8 = uVar23;
  FUN_1401a4a00(_TES__GetSingleton,*DAT_14338c8a0,1);
  FUN_1414a4c90(_BSShaderManager__State__GetSingleton,lVar5);
  *(longlong *)(*DAT_14338c8a0 + 0x18) = lVar5;
  NiCullingProcess__SetFrustum((NiCullingProcess *)*DAT_14338c8a0,(NiFrustum *)(lVar5 + 0x150));
  *(longlong *)(_LAB_14338c648 + 0x18) = lVar5;
  NiCullingProcess__SetFrustum(_LAB_14338c648,(NiFrustum *)(lVar5 + 0x150));
  LAB_143284cf0 = 1;
  FUN_1401a43c0(_TES__GetSingleton,*DAT_14338c8a0);
  LAB_143284cf0 = 0;
  *(undefined4 *)(lVar17 + 0x768) = uVar23;
  FUN_1402f0740();
  FUN_14124abf0(DAT_14315cd30);
  if (DAT_1431af6e0 != '\0') {
    FUN_14096cac0();
    plVar22 = (longlong *)FUN_141531620();
    cVar8 = (**(code **)(*plVar22 + 0x20))(plVar22);
    if (cVar8 != '\0') {
      FUN_14096cab0();
      FUN_140943dd0(1);
      *(undefined1 *)(_UI__GetSingleton + 0x1c0) = 1;
      if (bResetGameAfterStreamingInstall_StreamInstall != '\0') {
        FUN_140648cd0(_Main__GetSingleton);
      }
      FUN_140d0ab80(_sResourceArchiveList2_Archive,0,0,0);
      FUN_140d0ada0();
      FUN_140d0ad10();
      if ((_sIntroSequence_General != (char *)0x0) && (*_sIntroSequence_General != '\0')) {
        FUN_1411961b0(_gBGSMoviePlayer,_sIntroSequence_General,0,0xffffffff);
      }
    }
  }
  cVar8 = FUN_1405fc020(0);
  if (cVar8 == '\0') {
    FUN_140fa3fa0(_UI__GetSingleton);
  }
  FUN_1408f4270();
  FUN_140643c00(param_1);
  if (cVar9 != '\0') {
    UpdateTimeManager(_Main__GetSingleton);
  }
  JobListManager__WaitForFrameJobs();
  if (iRam00000001435f11d0 != 2) {
    Memory__static_ctor(0x1435f11e0,0x1435f11d0);
  }
  pSVar18 = MemoryManager__GetThreadScrapHeap((MemoryManager *)0x1435f11e0);
  ScrapHeap__sub(pSVar18);
  if (cVar9 == '\0') {
    FUN_140fa4c90(_UI__GetSingleton);
    uVar16 = FUN_14097b2e0();
    FUN_14097b490(uVar16);
  }
  cVar8 = FUN_1407479f0(_PlayerCharacter__GetSingleton);
  if (cVar8 != '\0') {
    (**(code **)(*_PlayerCharacter__GetSingleton + 0x5d0))();
  }
  if (cVar9 == '\0') {
    FUN_1411984b0(_BSMusicManager__GetSingleton);
    fUnkSoundUpdate();
    fUnkSoundUpdate2();
    uVar23 = *(undefined4 *)(lVar17 + 0x768);
    *(undefined4 *)(lVar17 + 0x768) = 0x4e;
    local_f4 = uVar23;
    if (*(char *)(param_1 + 0x16) == '\0') {
      uVar16 = FUN_1404ccf30();
      FUN_1411d7150(uVar16,0);
    }
    *(undefined4 *)(lVar17 + 0x768) = uVar23;
    FUN_1409c0bd0(_SkyrimVM__GetSingleton,0);
    FUN_1406d2060(local_100);
    FUN_14033fa30();
    FUN_140654710(_TaskQueueInterface__GetSingleton);
    FUN_140654880(_TaskQueueInterface__GetSingleton);
    BSTaskPool__sub(_TaskQueueInterface__GetSingleton);
    FUN_1406d2100(local_100);
    cVar9 = FUN_140fa37b0(_UI__GetSingleton,_InterfaceStrings__GetSingleton + 0x160);
    if (cVar9 != '\0') {
      uVar16 = (**(code **)(*_PlayerCharacter__GetSingleton + 0x308))();
      FUN_140432550(uVar16,1);
    }
  }
  if (iRam00000001435f11d0 != 2) {
    Memory__static_ctor(0x1435f11e0,0x1435f11d0);
  }
  pSVar18 = MemoryManager__GetThreadScrapHeap((MemoryManager *)0x1435f11e0);
  FUN_140cc5c80(pSVar18);
  FUN_14033fde0();
  FUN_14033c3a0();
  FUN_140ebc860();
  FUN_1414dea40(DAT_14338ca00);
  return;
}


