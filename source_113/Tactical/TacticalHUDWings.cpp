#include "sgp.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "TacticalHUDWings.h"
#include "Interface Panels.h"

void RenderTacticalHUDWings( BOOLEAN fDirty )
{
	(void)fDirty;
	// Legacy side armour-plate wing fillers intentionally removed:
	// the live tactical map now spans 100% of the screen behind floating dark OLED HUD islands.
	RenderTacticalOLEDGlass();
}
