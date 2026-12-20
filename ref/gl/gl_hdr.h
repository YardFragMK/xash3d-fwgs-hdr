/*
gl_hdr.h - optional HDR post-processing glue for the GL renderer
*/

#ifndef GL_HDR_H
#define GL_HDR_H

// registers the r_hdr* console variables
void R_HdrRegisterCvars( void );

// applies the effect to the current back buffer, call right before the buffer swap
void R_HdrFrame( void );

// restarts eye adaptation, call when a new map is loaded
void R_HdrResetAdaptation( void );

// releases the library and its GL objects, the GL context must still be current
void R_HdrShutdown( void );

#endif // GL_HDR_H
