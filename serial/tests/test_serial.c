#include "../win_listports.h"
#include <string.h>
#include <stdio.h>
int main(void)
{
    win_serial_port_list *p = NULL;
    p = win_serial_list_ports_append(p, "COM2", "b", "B", 2);
    p = win_serial_list_ports_append(p, "COM1", "a", "A", 3);
    if (!p || p->length != 2)
        return 1;
    win_serial_list_ports_sort(p);
    if (strcmp(p->items[0]->port_name, "COM1"))
        return 2;
    win_serial_list_ports_free(p);
    puts("win_serial: ok");
    return 0;
}














