#ifndef __TACTICAL_HUD_WINGS_H__
#define __TACTICAL_HUD_WINGS_H__

#include "types.h"

// Renders the widescreen tactical HUD extensions (Combat Intel on the left wing,
// Radio Feed on the right wing) when the game runs on resolutions wider than
// the standard interface panel (1024/800/640).
void RenderTacticalHUDWings( BOOLEAN fDirty );

#endif // __TACTICAL_HUD_WINGS_H__
