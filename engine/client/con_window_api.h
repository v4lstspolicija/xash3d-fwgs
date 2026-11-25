// lets the menu draw its own Console window (the Windows game's console)
#ifndef CON_WINDOW_API_H
#define CON_WINDOW_API_H
#define CON_WINDOW_API_VERSION 1
typedef struct con_window_api_s
{
	int version;
	unsigned int ( *Serial )( void );      // changes whenever lines are added or removed
	int ( *NumLines )( void );             // stored lines, oldest first
	const char *( *Line )( int i, int *length, int *wrapped ); // not 0-terminated; wrapped: continues on the next line
	void ( *Complete )( char *buf, int size ); // Tab completion in place, prints the matches
} con_window_api_t;
#endif
