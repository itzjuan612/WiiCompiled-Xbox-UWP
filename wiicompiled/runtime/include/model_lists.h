#pragma once

// mkw100: the walks over a scene's models with fewer waits for memory, for scenes that scene_groups.cpp does not handle itself.
struct CpuContext;

// next: the function itself, from the wrapper that is registered for it.
void ModelLists_UpdateScnRoot(CpuContext* ctx, void (*next)(CpuContext*));  // model_lists.cpp: ScnMgr::UpdateScnRoot
void ModelUpdate_SwitchScnRoot(CpuContext* ctx, void (*next)(CpuContext*));  // model_update_ahead.cpp: ScnMgr::SwitchScnRoot
void ModelUpdate_Update(CpuContext* ctx, void (*next)(CpuContext*));         // and ModelDirector::Update
