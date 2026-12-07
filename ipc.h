/* See LICENSE for license details. */

#ifndef IPC_H
#define IPC_H

int  ipcstart(void);          /* create/listen socket, returns fd or -1 */
void ipcstop(void);
int  ipcfd(void);             /* listen fd, -1 if none */
int  ipcserve(int fd);        /* accept + handle one client, returns 1 if activity */

#endif /* IPC_H */
