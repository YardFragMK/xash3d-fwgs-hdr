/*
gl_hdr.c - optional HDR post-processing glue for the GL renderer

The effect itself lives in an external library (hdr.dll). This file loads it
at runtime, so the renderer keeps working when the library is missing, and
feeds it the window size, the frame time and the r_hdr* console variables.

Safety measures:
- the "-nohdr" launch parameter keeps the library from ever being loaded
- the library's ABI version is verified before any other call
- unsupported OpenGL context types are rejected up front
- a failure of any kind disables the effect until the renderer restarts,
  the reason is printed once and can be queried with r_hdr_info
*/

#include "gl_local.h"
#include "gl_hdr.h"
#include "hdr.h"

#if XASH_WIN32
#include <windows.h>
#endif

CVAR_DEFINE_AUTO( r_hdr, "3", FCVAR_GLCONFIG, "HDR level: 0 - off, 1 - light, 2 - medium, 3 - strong (requires hdr.dll)" );

// The cvars below override a single value of the selected level, -1 keeps the level's value.
// They are intentionally not saved in the config, so experiments do not outlive the session.
CVAR_DEFINE_AUTO( r_hdr_bloom, "-1", 0, "bloom intensity override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_threshold, "-1", 0, "bloom threshold override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_expand, "-1", 0, "highlight expansion override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_key, "-1", 0, "eye adaptation target brightness override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_exposure_min, "-1", 0, "lowest exposure override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_exposure_max, "-1", 0, "highest exposure override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_adapt_rise, "-1", 0, "adaptation speed override when the scene gets darker (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_adapt_fall, "-1", 0, "adaptation speed override when the scene gets brighter (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_whitepoint, "-1", 0, "Reinhard white point override (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_tonemap, "-1", 0, "tone mapping override: 0 - Reinhard, 1 - ACES (-1 - use level)" );
CVAR_DEFINE_AUTO( r_hdr_debug, "0", 0, "HDR debug view: 1 - raw scene copy, 2 - bloom only, 3 - exposure as gray" );

typedef struct
{
	float bloom;
	float threshold;
	float expand;
	float key;
	float exposure_min;
	float exposure_max;
	float adapt_rise;
	float adapt_fall;
	float whitepoint;
	int tonemap;
} hdr_preset_t;

// index 0 is level 1, index 2 is level 3
static const hdr_preset_t hdr_presets[] = {
	// bloom threshold expand key   expMin expMax rise  fall  white tonemap
	{ 0.35f, 1.00f, 1.5f, 0.20f, 0.70f, 1.80f, 1.0f, 3.0f, 2.0f, 0 }, // 1: light
	{ 0.60f, 0.90f, 3.0f, 0.22f, 0.50f, 3.00f, 0.8f, 2.5f, 3.0f, 0 }, // 2: medium
	{ 1.00f, 0.70f, 5.0f, 0.20f, 0.35f, 4.00f, 0.5f, 2.0f, 4.0f, 1 }, // 3: strong
};

static struct
{
	void *lib;
	qboolean inited; // Hdr_Init succeeded, Hdr_Shutdown must be called
	qboolean ready;  // the library is usable

	int ( *GetAbiVersion )( void );
	const char *( *GetVersionString )( void );
	int ( *Init )( void );
	void ( *Shutdown )( void );
	void ( *Resize )( int width, int height );
	void ( *Render )( float deltaTime );
	int ( *HasFaulted )( void );
	void ( *GetDefaultSettings )( HdrSettings *out );
	void ( *SetSettings )( const HdrSettings *settings );
	void ( *ResetAdaptation )( void );
	const char *( *GetLastError )( void );
} hdr;

static qboolean hdr_tried;    // loading was attempted
static qboolean hdr_failed;   // something went wrong, the effect stays off until the renderer restarts
static qboolean hdr_nohdr;    // disabled with the -nohdr launch parameter
static char hdr_failure[256]; // reason of the failure, shown by r_hdr_info
static double hdr_lasttime;

static void *R_HdrGetSymbol( const char *name )
{
#if XASH_WIN32
	return (void *)GetProcAddress( (HMODULE)hdr.lib, name );
#else
	return NULL;
#endif
}

static void R_HdrUnload( void )
{
#if XASH_WIN32
	if( hdr.lib )
		FreeLibrary( (HMODULE)hdr.lib );
#endif
	memset( &hdr, 0, sizeof( hdr ) );
}

static void R_HdrFail( const char *reason )
{
	Q_strncpy( hdr_failure, reason, sizeof( hdr_failure ) );
	hdr_failed = true;

	gEngfuncs.Con_Printf( S_ERROR "HDR: %s\n", reason );
	gEngfuncs.Con_Printf( "HDR: the effect is disabled until the renderer restarts (vid_restart), see r_hdr_info\n" );
}

static qboolean R_HdrLoad( void )
{
#if XASH_WIN32
	char msg[256];

	hdr.lib = (void *)LoadLibraryA( "hdr.dll" );
	if( !hdr.lib )
	{
		const DWORD err = GetLastError();
		const char *hint = "";

		if( err == ERROR_BAD_EXE_FORMAT )
			hint = ", the architecture does not match the engine (x86 and x64 builds are not interchangeable)";
		else if( err == ERROR_MOD_NOT_FOUND )
			hint = ", hdr.dll was not found next to the engine or one of its dependencies is missing";

		Q_snprintf( msg, sizeof( msg ), "hdr.dll could not be loaded (Windows error %lu%s)", (unsigned long)err, hint );
		R_HdrFail( msg );
		return false;
	}

	// the ABI version is verified before anything else is touched
	*(void **)&hdr.GetAbiVersion = R_HdrGetSymbol( "Hdr_GetAbiVersion" );
	if( !hdr.GetAbiVersion )
	{
		R_HdrFail( "hdr.dll comes from an incompatible version (no ABI information), use the matching hdr.dll" );
		return false;
	}

	if( hdr.GetAbiVersion() != HDR_ABI_VERSION )
	{
		Q_snprintf( msg, sizeof( msg ), "hdr.dll has ABI version %d but the engine expects %d, use the matching hdr.dll",
			hdr.GetAbiVersion(), HDR_ABI_VERSION );
		R_HdrFail( msg );
		return false;
	}

	*(void **)&hdr.GetVersionString = R_HdrGetSymbol( "Hdr_GetVersionString" );
	*(void **)&hdr.Init = R_HdrGetSymbol( "Hdr_Init" );
	*(void **)&hdr.Shutdown = R_HdrGetSymbol( "Hdr_Shutdown" );
	*(void **)&hdr.Resize = R_HdrGetSymbol( "Hdr_Resize" );
	*(void **)&hdr.Render = R_HdrGetSymbol( "Hdr_Render" );
	*(void **)&hdr.HasFaulted = R_HdrGetSymbol( "Hdr_HasFaulted" );
	*(void **)&hdr.GetDefaultSettings = R_HdrGetSymbol( "Hdr_GetDefaultSettings" );
	*(void **)&hdr.SetSettings = R_HdrGetSymbol( "Hdr_SetSettings" );
	*(void **)&hdr.ResetAdaptation = R_HdrGetSymbol( "Hdr_ResetAdaptation" );
	*(void **)&hdr.GetLastError = R_HdrGetSymbol( "Hdr_GetLastError" );

	if( !hdr.GetVersionString || !hdr.Init || !hdr.Shutdown || !hdr.Resize || !hdr.Render || !hdr.HasFaulted
		|| !hdr.GetDefaultSettings || !hdr.SetSettings || !hdr.ResetAdaptation || !hdr.GetLastError )
	{
		R_HdrFail( "hdr.dll is missing required exports" );
		return false;
	}

	return true;
#else
	R_HdrFail( "dynamic loading is implemented only for Windows" );
	return false;
#endif
}

// returns the cvar value when it was set by the user, otherwise the value from the selected level
#define HDR_PICK( cvar, preset ) (( cvar ).value >= 0.0f ? ( cvar ).value : ( preset ))

static void R_HdrApplyCvars( void )
{
	const int level = bound( 1, (int)r_hdr.value, (int)ARRAYSIZE( hdr_presets ) );
	const hdr_preset_t *p = &hdr_presets[level - 1];
	HdrSettings s;

	hdr.GetDefaultSettings( &s );
	s.bloomIntensity = HDR_PICK( r_hdr_bloom, p->bloom );
	s.bloomThreshold = HDR_PICK( r_hdr_threshold, p->threshold );
	s.highlightExpand = HDR_PICK( r_hdr_expand, p->expand );
	s.exposureKey = HDR_PICK( r_hdr_key, p->key );
	s.minExposure = HDR_PICK( r_hdr_exposure_min, p->exposure_min );
	s.maxExposure = HDR_PICK( r_hdr_exposure_max, p->exposure_max );
	s.exposureRiseSpeed = HDR_PICK( r_hdr_adapt_rise, p->adapt_rise );
	s.exposureFallSpeed = HDR_PICK( r_hdr_adapt_fall, p->adapt_fall );
	s.whitePoint = HDR_PICK( r_hdr_whitepoint, p->whitepoint );
	s.tonemapper = (int)HDR_PICK( r_hdr_tonemap, (float)p->tonemap );
	s.debugView = (int)r_hdr_debug.value;
	hdr.SetSettings( &s ); // the library clamps invalid values on its own
}

static void R_HdrInfo_f( void )
{
	const char *status;

	if( hdr_nohdr )
		status = "disabled by the -nohdr launch parameter";
	else if( hdr_failed )
		status = "FAILED, the effect is off until vid_restart";
	else if( r_hdr.value <= 0.0f )
		status = "off (r_hdr 0)";
	else if( hdr.ready )
		status = "active";
	else
		status = "waiting, the library is loaded once a map is running";

	gEngfuncs.Con_Printf( "HDR engine glue: %s\n", HDR_VERSION_STRING );
	if( hdr.lib )
		gEngfuncs.Con_Printf( "HDR library:     %s (ABI %d)\n", hdr.GetVersionString(), hdr.GetAbiVersion() );
	else
		gEngfuncs.Con_Printf( "HDR library:     not loaded (ABI %d expected)\n", HDR_ABI_VERSION );
	gEngfuncs.Con_Printf( "Status:          %s\n", status );
	gEngfuncs.Con_Printf( "Level:           %d\n", (int)r_hdr.value );

	if( hdr_failed )
		gEngfuncs.Con_Printf( "Reason:          %s\n", hdr_failure );

	gEngfuncs.Con_Printf( "GL_VENDOR:       %s\n", glConfig.vendor_string );
	gEngfuncs.Con_Printf( "GL_RENDERER:     %s\n", glConfig.renderer_string );
	gEngfuncs.Con_Printf( "GL_VERSION:      %s\n", glConfig.version_string );
	gEngfuncs.Con_Printf( "Please include this output in bug reports.\n" );
}

void R_HdrRegisterCvars( void )
{
	gEngfuncs.Cvar_RegisterVariable( &r_hdr );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_bloom );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_threshold );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_expand );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_key );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_exposure_min );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_exposure_max );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_adapt_rise );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_adapt_fall );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_whitepoint );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_tonemap );
	gEngfuncs.Cvar_RegisterVariable( &r_hdr_debug );

	gEngfuncs.Cmd_AddCommand( "r_hdr_info", R_HdrInfo_f, "display HDR status and renderer info for bug reports" );

	hdr_nohdr = gEngfuncs.Sys_CheckParm( "-nohdr" ) ? true : false;
	if( hdr_nohdr )
		gEngfuncs.Con_Printf( "HDR: disabled by the -nohdr launch parameter\n" );
}

void R_HdrFrame( void )
{
	double now = gEngfuncs.pfnTime();
	float dt = ( hdr_lasttime > 0.0 ) ? (float)( now - hdr_lasttime ) : 0.0f;

	hdr_lasttime = now;

	if( hdr_nohdr || hdr_failed || r_hdr.value <= 0.0f )
		return;

	// the menu, the console background and cinematics are left untouched
	if( ENGINE_GET_PARM( PARM_CONNSTATE ) != ca_active )
		return;

	// lazy initialization: the GL context is guaranteed to be current here
	if( !hdr_tried )
	{
		char msg[256];

		hdr_tried = true;

		// core profile, GLES and similar contexts lack the legacy functions the library relies on
		if( glConfig.context != CONTEXT_TYPE_GL )
		{
			R_HdrFail( "not supported with this OpenGL context type, a legacy or compatibility context is required (do not use -glcore)" );
			return;
		}

		if( !R_HdrLoad() )
		{
			R_HdrUnload();
			return;
		}

		if( !hdr.Init() )
		{
			Q_snprintf( msg, sizeof( msg ), "initialization failed: %s", hdr.GetLastError() );
			R_HdrFail( msg );
			R_HdrUnload();
			return;
		}

		hdr.inited = true;
		hdr.ready = true;
		gEngfuncs.Con_Printf( "HDR: initialized (%s)\n", hdr.GetVersionString() );
	}

	if( !hdr.ready )
		return;

	R_HdrApplyCvars();
	hdr.Resize( gpGlobals->width, gpGlobals->height );
	hdr.Render( dt );

	// the library disables itself after repeated OpenGL errors or an unusable state
	if( hdr.HasFaulted() )
	{
		char msg[256];

		Q_snprintf( msg, sizeof( msg ), "the library disabled itself: %s", hdr.GetLastError() );
		R_HdrFail( msg );
		hdr.ready = false;
	}
}

void R_HdrResetAdaptation( void )
{
	if( hdr.ready )
		hdr.ResetAdaptation();
}

void R_HdrShutdown( void )
{
	gEngfuncs.Cmd_RemoveCommand( "r_hdr_info" );

	if( hdr.inited )
		hdr.Shutdown();

	R_HdrUnload();

	// a renderer restart gives the effect a fresh start
	hdr_tried = false;
	hdr_failed = false;
	hdr_failure[0] = '\0';
	hdr_lasttime = 0.0;
}
