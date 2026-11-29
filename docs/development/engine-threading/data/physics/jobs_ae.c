===== d 0x1406d3130
{"error":"No function found for 0x1406d3130"}
===== d 0x1406d2aa0
void Job_Ragdoll_post_physics
               (undefined8 param_1,undefined8 param_2,undefined8 param_3,undefined8 param_4)
{
  longlong lVar1;
  undefined8 uVar2;
  uint uVar3;
  longlong unaff_GS_OFFSET;
  undefined1 local_res10 [8];
  undefined1 local_res18;
  
  WaitForJobTask(0,0xd,param_3,param_4,0xfffffffffffffffe);
  lVar1 = *(longlong *)(*(longlong *)(unaff_GS_OFFSET + 0x58) + (ulonglong)_tlsIndex * 8);
  uVar3 = *(uint *)(lVar1 + 0x688);
  if (uVar3 == 0) {
    LOCK();
    UNLOCK();
    uVar3 = 1 << ((char)_LAB_142013ae0 + 1U & 0x1f);
    _LAB_142013ae0 = _LAB_142013ae0 + 1;
    *(uint *)(lVar1 + 0x688) = uVar3;
  }
  local_res18 = (uVar3 & DAT_14319aec0) != 0;
  if (uVar3 == 0) {
    LOCK();
    UNLOCK();
    uVar3 = 1 << ((char)_LAB_142013ae0 + 1U & 0x1f);
    _LAB_142013ae0 = _LAB_142013ae0 + 1;
    *(uint *)(lVar1 + 0x688) = uVar3;
  }
  DAT_14319aec0 = uVar3 | DAT_14319aec0;
  LOCK();
  UNLOCK();
  uVar2 = GetJobListByIndex(8);
  FUN_140cf6a70(local_res10,uVar2);
  FUN_140770f40(_ProcessLists__GetSingleton,uVar2);
  FUN_140cf6a80(local_res10);
  JobList__Begin(uVar2,0,0);
  JobList__Finish(uVar2);
  JobList__CallClear(uVar2);
  FUN_1407c72a0(uRam000000014319a088);
  FUN_1406d1f90(local_res18);
  SetJobTaskEvent(0xf);
  return;
}
===== d 0x1406d2600
void Job_Actor_movement(undefined8 param_1,undefined8 param_2,undefined8 param_3,undefined8 param_4)
{
  undefined8 uVar1;
  undefined1 local_res10 [24];
  
  uVar1 = GetJobListByIndex(4,param_2,param_3,param_4,0xfffffffffffffffe);
  FUN_140cf6a70(local_res10,uVar1);
  FUN_140769c60(_ProcessLists__GetSingleton,0,uVar1);
  FUN_140cf6a80(local_res10);
  JobList__Begin(uVar1,0,0);
  JobList__Finish(uVar1);
  JobList__CallClear(uVar1);
  return;
}
===== d 0x1406d2540
void Job_Actor_update(undefined8 param_1,undefined8 param_2,undefined8 param_3,undefined8 param_4)
{
  undefined8 uVar1;
  undefined1 local_res10 [24];
  
  uVar1 = GetJobListByIndex(3,param_2,param_3,param_4,0xfffffffffffffffe);
  FUN_140cf6a70(local_res10,uVar1);
  FUN_140770410(_ProcessLists__GetSingleton,0,0,uVar1);
  FUN_140cf6a80(local_res10);
  JobList__Begin(uVar1,0,0);
  JobList__Finish(uVar1);
  JobList__CallClear(uVar1);
  SetJobTaskEvent(4);
  return;
}
===== d 0x1406d2510
void Job_Wait_Player_Update_1(void)
{
  WaitForJobTask(0,3);
  WaitForJobTask(1);
  return;
}
===== d 0x1406d25c0
{"error":"No function found for 0x1406d25c0"}
===== d 0x1406d3160
{"error":"No function found for 0x1406d3160"}
===== d 0x1406d2ef0
{"error":"No function found for 0x1406d2ef0"}
===== d 0x1406d28f0
void Job_Ragdoll_animation(void)
{
  FUN_140770dc0(_ProcessLists__GetSingleton);
  SetJobTaskEvent(9);
  return;
}
===== d 0x1406d2780
void Job_Player_animation(void)
{
  BGSFootIkRaycastInterfaceDB__sub(uRam0000000143137788);
  FUN_140770ca0(_ProcessLists__GetSingleton);
  return;
}
===== d 0x1406d2670
void Job_Actor_animation(void)
{
  longlong lVar1;
  undefined8 uVar2;
  uint uVar3;
  undefined8 in_R9;
  longlong unaff_GS_OFFSET;
  undefined1 local_res10 [8];
  undefined1 local_res18;
  undefined8 uVar4;
  
  uVar4 = 0xfffffffffffffffe;
  lVar1 = *(longlong *)(*(longlong *)(unaff_GS_OFFSET + 0x58) + (ulonglong)_tlsIndex * 8);
  uVar3 = *(uint *)(lVar1 + 0x688);
  if (uVar3 == 0) {
    LOCK();
    UNLOCK();
    uVar3 = 1 << ((char)_LAB_142013ae0 + 1U & 0x1f);
    _LAB_142013ae0 = _LAB_142013ae0 + 1;
    *(uint *)(lVar1 + 0x688) = uVar3;
  }
  local_res18 = (uVar3 & DAT_14319aec0) != 0;
  if (uVar3 == 0) {
    LOCK();
    UNLOCK();
    uVar3 = 1 << ((char)_LAB_142013ae0 + 1U & 0x1f);
    _LAB_142013ae0 = _LAB_142013ae0 + 1;
    *(uint *)(lVar1 + 0x688) = uVar3;
  }
  DAT_14319aec0 = uVar3 | DAT_14319aec0;
  LOCK();
  UNLOCK();
  uVar2 = GetJobListByIndex(5);
  FUN_140cf6a70(local_res10,uVar2);
  FUN_1407709c0(_ProcessLists__GetSingleton,uVar2);
  FUN_140cf6a80(local_res10);
  JobList__Begin(uVar2,0,0,in_R9,uVar4);
  JobList__Finish(uVar2);
  JobList__CallClear(uVar2);
  SetJobTaskEvent(7);
  FUN_1406d1f90(local_res18);
  return;
}
===== d 0x1406d2420
void Job_TES_animation(void)
{
  undefined8 uVar1;
  undefined8 in_R9;
  undefined1 local_res10 [24];
  undefined8 uVar2;
  
  uVar2 = 0xfffffffffffffffe;
  uVar1 = GetJobListByIndex(7);
  FUN_140cf6a70(local_res10,uVar1);
  FUN_14019ea90(_TES__GetSingleton,uVar1);
  FUN_140cf6a80(local_res10);
  JobList__Begin(uVar1,0,0,in_R9,uVar2);
  JobList__Finish(uVar1);
  JobList__CallClear(uVar1);
  FUN_1402b1cf0(0);
  SetJobTaskEvent(0x18);
  return;
}
