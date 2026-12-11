#ifndef __WEB_H
#define __WEB_H

#define WEB_TASK_PRIORITY   (tskIDLE_PRIORITY + 1)
#define WEB_TASK_STACK      (configMINIMAL_STACK_SIZE * 2)

/* Brings up the CYW43 chip, starts the AP_SSID access point, a DHCP server and
 * the web server on http://192.168.4.1, then calls led_ready.
 */
void web_task(void *params);

#endif /* __WEB_H */
