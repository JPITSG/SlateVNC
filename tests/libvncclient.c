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
    if (argc < 3) return 2;
    int colors = 0, rgb565 = 0;
    for (int i = 3; i < argc; ++i) {
        if (!strcmp(argv[i], "colors"))
            colors = 1;
        else if (!strcmp(argv[i], "rgb565"))
            rgb565 = 1;
        else
            return 2;
    }
    rfbClient* client = rgb565 ? rfbGetClient(5, 3, 2) : rfbGetClient(8, 3, 4);
    if (!client) return 3;
    if (rgb565) {
        client->format.depth = 16;
        client->format.redMax = client->format.blueMax = 31;
        client->format.greenMax = 63;
        client->format.redShift = 11;
        client->format.greenShift = 5;
        client->format.blueShift = 0;
    }
    client->GetPassword = password;
    client->GotFrameBufferUpdate = updated;
    client->appData.encodingsString = argv[2];
    client->appData.enableJPEG = FALSE;
    client->serverHost = strdup("127.0.0.1");
    client->serverPort = atoi(argv[1]);
    if (!rfbInitClient(client, NULL, NULL)) return 3;
    while (!complete) {
        /* A small frame can arrive in the same read as an earlier server message. */
        if (!client->buffered && WaitForMessage(client, 3000000) <= 0) return 4;
        if (!HandleRFBServerMessage(client)) return 4;
    }
    const int width = client->width, height = client->height;
    if (width < 64 || height < 64) return 5;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            unsigned rgb =
                x < 64 && y < 64 ? 0x123456 : ((x & 255) << 16) | ((y & 255) << 8) | ((x + y) & 255);
            if (colors) {
                int i = y < 48 ? x + y : x / 4 + y / 4;
                rgb = 0x100000 + i % (y < 48 ? 2 : y < 60 ? 4 : 16) * 0x050703;
            }
            if (rgb565) {
                unsigned red = ((rgb >> 16) * 31 + 127) / 255;
                unsigned green = (((rgb >> 8) & 255) * 63 + 127) / 255;
                unsigned blue = ((rgb & 255) * 31 + 127) / 255;
                unsigned expected = (red << 11) | (green << 5) | blue;
                if (((uint16_t*)client->frameBuffer)[y * width + x] != expected) return 6;
                continue;
            }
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
