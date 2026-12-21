/* Optional test against an independent LibVNCClient installation. */
#include <rfb/rfbclient.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int complete;
static void updated(rfbClient* client, int x, int y, int w, int h) {
    if (x + w == client->width && y + h == client->height) complete = 1;
}
static char* password(rfbClient* client) {
    (void)client;
    return strdup("Test123!");
}
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    rfbClient* client = rfbGetClient(8, 3, 4);
    client->GetPassword = password;
    client->GotFrameBufferUpdate = updated;
    client->appData.encodingsString = argv[2];
    client->appData.enableJPEG = FALSE;
    client->serverHost = strdup("127.0.0.1");
    client->serverPort = atoi(argv[1]);
    if (!rfbInitClient(client, NULL, NULL)) return 3;
    while (!complete) {
        if (WaitForMessage(client, 3000000) <= 0 || !HandleRFBServerMessage(client)) return 4;
    }
    const int width = client->width, height = client->height;
    if (width < 64 || height < 64) return 5;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            unsigned rgb =
                x < 64 && y < 64 ? 0x123456 : ((x & 255) << 16) | ((y & 255) << 8) | ((x + y) & 255);
            unsigned p = ((uint32_t*)client->frameBuffer)[y * width + x];
            unsigned v = (((p >> client->format.redShift) & 255) << 16) |
                         (((p >> client->format.greenShift) & 255) << 8) |
                         ((p >> client->format.blueShift) & 255);
            if (v != rgb) return 6;
        }
    free(client->frameBuffer);
    rfbClientCleanup(client);
    printf("%s passed at %d x %d\n", argv[2], width, height);
    return 0;
}
