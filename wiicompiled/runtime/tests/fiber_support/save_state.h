#pragma once

// These tests keep no save states of whole races, so nothing is registered. The copying of the guest threads is in fiber_manager.cpp.
#define MKW_SAVE_STATE(...)
#define MKW_SAVE_STATE_OWN(...)
#define MKW_SAVE_STATE_KEPT(...)
#define MKW_SAVE_STATE_FIELDS(...)
#define MKW_SAVE_STATE_PART(...)
