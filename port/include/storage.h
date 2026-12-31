/* storage.h - where the big files are: with the rest, or on an SD card (storage.c). */
#ifndef PORT_STORAGE_H
#define PORT_STORAGE_H
const char *port_storage_big(void);              /* the folder on the card they are in; "": with the rest */
const char *port_storage_card(void);             /* the card in the device now; "": none */
const char *port_storage_home(void);             /* the app's own folder */
int  port_storage_has_game(const char *dir);
int  port_storage_missing(void);                 /* they are on a card that is not there */
void port_storage_use(const char *card);
unsigned long long port_storage_free(const char *dir);
void port_storage_ask_move(void);                /* to the other place, at the next start */
void port_storage_no_move(void);
int  port_storage_moving(void);
int  port_storage_to_card(void);
enum { PORT_MOVE_READ = 1, PORT_MOVE_WRITE, PORT_MOVE_FULL, PORT_MOVE_DIFFERS, PORT_MOVE_NO_CARD, PORT_MOVE_STOPPED };
int  port_storage_move(void);                    /* 0: done */
extern volatile unsigned long long port_storage_done, port_storage_total;
extern volatile int port_storage_stop;
#endif
