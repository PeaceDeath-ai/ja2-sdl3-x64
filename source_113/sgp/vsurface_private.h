#ifndef __VSURFACE_PRIVATE_
#define __VSURFACE_PRIVATE_

#include "VideoSurface.h"

// ***********************************************************************
// 
// PRIVATE, INTERNAL Header used by other SGP Internal modules
//
// Allows direct access to underlying VideoSurface Implementation
//
// ***********************************************************************

VideoSurface* GetVideoSurfaceDDSurface( HVSURFACE hVSurface );
VideoSurface*	GetVideoSurfaceDDSurfaceOne( HVSURFACE hVSurface );

HVSURFACE CreateVideoSurfaceFromVideoSurface( VideoSurface *pSurface );

VideoSurface* GetVideoSurfaceVS( HVSURFACE hVSurface );

#endif