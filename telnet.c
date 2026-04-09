#include "efi.h"
#include "telnet.h"

// ============================================================
// Telnet server — listens on port 2323, provides a command shell
// ============================================================

static EFI_BOOT_SERVICES *TBS;
static EFI_SYSTEM_TABLE *TST;
static EFI_TCP4_PROTOCOL *ListenTcp = NULL;
static EFI_TCP4_PROTOCOL *ClientTcp = NULL;
static EFI_HANDLE ListenHandle = NULL;
static EFI_HANDLE ClientHandle = NULL;
static EFI_SERVICE_BINDING_PROTOCOL *TcpSB = NULL;

// State machine
typedef enum {
    TEL_INIT,        // trying to set up
    TEL_LISTENING,   // waiting for connection
    TEL_AUTH,        // waiting for password
    TEL_CONNECTED,   // authenticated, running shell
    TEL_FAILED       // no TCP4 available
} TelnetState;

static TelnetState tel_state = TEL_INIT;

// Password (stored in plaintext — this is telnet, not SSH)
static char tel_password[32] = "defiant";
static char tel_input[256];
static int  tel_input_len = 0;

// Buffers
static char tel_outbuf[1024];
static char tel_rxbuf[256];

// Completion events and tokens
static EFI_EVENT listen_event = NULL;
static EFI_TCP4_LISTEN_TOKEN listen_token;
static volatile bool listen_done = false;

static EFI_EVENT rx_event = NULL;
static EFI_TCP4_IO_TOKEN rx_token;
static EFI_TCP4_RECEIVE_DATA rx_data;
static EFI_TCP4_FRAGMENT_DATA rx_frag;
static volatile bool rx_pending = false;
static volatile bool rx_done = false;

static EFI_EVENT tx_event = NULL;
static EFI_TCP4_IO_TOKEN tx_token;
static EFI_TCP4_TRANSMIT_DATA tx_data;
static EFI_TCP4_FRAGMENT_DATA tx_frag;
static volatile bool tx_pending = false;

// Helpers
static void tel_memcpy(void *d, const void *s, int n) {
    char *dd = d; const char *ss = s;
    while (n--) *dd++ = *ss++;
}
static void tel_memset(void *d, int v, int n) {
    char *dd = d;
    while (n--) *dd++ = (char)v;
}
static int tel_strlen(const char *s) {
    int n = 0; while (*s++) n++; return n;
}
static int tel_strcmp(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a - *b;
}

// Callbacks
static void EFIAPI listen_callback(EFI_EVENT ev __attribute__((unused)), void *ctx __attribute__((unused))) {
    listen_done = true;
}
static void EFIAPI rx_callback(EFI_EVENT ev __attribute__((unused)), void *ctx __attribute__((unused))) {
    rx_done = true;
}
static void EFIAPI tx_callback(EFI_EVENT ev __attribute__((unused)), void *ctx __attribute__((unused))) {
    tx_pending = false;
}

// Send a string to the telnet client
static void tel_send(const char *str) {
    if (!ClientTcp || tx_pending) return;
    int len = tel_strlen(str);
    if (len > (int)sizeof(tel_outbuf)) len = sizeof(tel_outbuf);
    tel_memcpy(tel_outbuf, str, len);

    tx_frag.FragmentLength = len;
    tx_frag.FragmentBuffer = tel_outbuf;
    tx_data.Push = true;
    tx_data.Urgent = false;
    tx_data.DataLength = len;
    tx_data.FragmentCount = 1;
    tx_data.FragmentTable[0] = tx_frag;
    tx_token.Packet.TxData = &tx_data;
    tx_pending = true;

    ClientTcp->Transmit(ClientTcp, &tx_token);
}

// Start receiving
static void tel_start_rx(void) {
    if (!ClientTcp || rx_pending) return;
    rx_frag.FragmentLength = sizeof(tel_rxbuf);
    rx_frag.FragmentBuffer = tel_rxbuf;
    rx_data.UrgentFlag = false;
    rx_data.DataLength = sizeof(tel_rxbuf);
    rx_data.FragmentCount = 1;
    rx_data.FragmentTable[0] = rx_frag;
    rx_token.Packet.RxData = &rx_data;
    rx_done = false;
    rx_pending = true;
    ClientTcp->Receive(ClientTcp, &rx_token);
}

// External: terminal command executor (defined in main.c)
// We'll use a simpler approach: implement basic commands inline
static void tel_exec_cmd(void) {
    tel_input[tel_input_len] = 0;

    // Trim trailing \r\n
    while (tel_input_len > 0 && (tel_input[tel_input_len-1] == '\r' || tel_input[tel_input_len-1] == '\n'))
        tel_input[--tel_input_len] = 0;

    if (tel_input_len == 0) {
        tel_send("dEFIant> ");
        return;
    }

    if (tel_strcmp(tel_input, "help") == 0) {
        tel_send("Commands: help, time, ls, passwd, exit\r\n");
    } else if (tel_strcmp(tel_input, "exit") == 0 || tel_strcmp(tel_input, "quit") == 0) {
        tel_send("Goodbye.\r\n");
        // Close connection — will reset to listening
        EFI_TCP4_COMPLETION_TOKEN close_tok;
        TBS->CreateEvent(0, 0, NULL, NULL, &close_tok.Event);
        ClientTcp->Close(ClientTcp, &close_tok);
        TBS->CloseEvent(close_tok.Event);
        if (ClientHandle) {
            TcpSB->DestroyChild(TcpSB, ClientHandle);
            ClientHandle = NULL;
            ClientTcp = NULL;
        }
        tel_state = TEL_LISTENING;
        listen_done = false;
        ListenTcp->Accept(ListenTcp, &listen_token);
        tel_input_len = 0;
        return;
    } else if (tel_strcmp(tel_input, "time") == 0) {
        EFI_TIME t;
        TST->RuntimeServices->GetTime(&t, NULL);
        char buf[32];
        buf[0] = '0' + t.Hour/10; buf[1] = '0' + t.Hour%10;
        buf[2] = ':';
        buf[3] = '0' + t.Minute/10; buf[4] = '0' + t.Minute%10;
        buf[5] = ':';
        buf[6] = '0' + t.Second/10; buf[7] = '0' + t.Second%10;
        buf[8] = '\r'; buf[9] = '\n'; buf[10] = 0;
        tel_send(buf);
    } else if (tel_strcmp(tel_input, "ls") == 0) {
        tel_send("(ls not available via telnet yet)\r\n");
    } else if (tel_input[0] == 'p' && tel_input[1] == 'a' && tel_input[2] == 's' &&
               tel_input[3] == 's' && tel_input[4] == 'w' && tel_input[5] == 'd' && tel_input[6] == ' ') {
        // passwd <newpass>
        char *newpw = tel_input + 7;
        int pwlen = tel_strlen(newpw);
        if (pwlen > 0 && pwlen < 31) {
            tel_memcpy(tel_password, newpw, pwlen + 1);
            // Save to EFI variable
            CHAR16 wname[] = u"dEFIantPasswd";
            EFI_GUID ag = {0xAA550001, 0xBEEF, 0xCAFE, {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08}};
            TST->RuntimeServices->SetVariable(wname, &ag,
                EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                pwlen + 1, newpw);
            tel_send("Password changed.\r\n");
        } else {
            tel_send("Usage: passwd <newpassword>\r\n");
        }
    } else {
        tel_send("Unknown command. Type 'help'.\r\n");
    }

    tel_input_len = 0;
    tel_send("dEFIant> ");
}

void telnet_set_password(const char *pw) {
    int len = tel_strlen(pw);
    if (len > 30) len = 30;
    tel_memcpy(tel_password, pw, len);
    tel_password[len] = 0;
}

bool telnet_active(void) {
    return tel_state != TEL_FAILED && tel_state != TEL_INIT;
}

void telnet_init(EFI_SYSTEM_TABLE *st, EFI_BOOT_SERVICES *bs) {
    TBS = bs;
    TST = st;

    // Try to load saved password from EFI variable
    {
        CHAR16 wname[] = u"dEFIantPasswd";
        EFI_GUID ag = {0xAA550001, 0xBEEF, 0xCAFE, {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08}};
        UINTN sz = sizeof(tel_password) - 1;
        if (st->RuntimeServices->GetVariable(wname, &ag, NULL, &sz, tel_password) == EFI_SUCCESS) {
            tel_password[sz] = 0;
        }
    }

    // Connect all network controllers to ensure TCP/IP stack is loaded
    {
        EFI_GUID snp_guid = EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
        UINTN nh = 0;
        EFI_HANDLE *nhandles = NULL;
        if (bs->LocateHandleBuffer(2, &snp_guid, NULL, &nh, &nhandles) == EFI_SUCCESS) {
            for (UINTN i = 0; i < nh; i++) {
                bs->ConnectController(nhandles[i], NULL, NULL, true);
            }
            bs->FreePool(nhandles);
        }
    }

    // Give network drivers a moment to initialize
    bs->Stall(500000); // 500ms

    // Find TCP4 Service Binding
    EFI_GUID sb_guid = EFI_TCP4_SERVICE_BINDING_GUID;
    UINTN hcount = 0;
    EFI_HANDLE *handles = NULL;
    if (bs->LocateHandleBuffer(2, &sb_guid, NULL, &hcount, &handles) != EFI_SUCCESS || hcount == 0) {
        tel_state = TEL_FAILED;
        return;
    }
    bs->HandleProtocol(handles[0], &sb_guid, (void**)&TcpSB);
    bs->FreePool(handles);
    if (!TcpSB) { tel_state = TEL_FAILED; return; }

    // Create listener TCP4 child
    if (TcpSB->CreateChild(TcpSB, &ListenHandle) != EFI_SUCCESS) {
        tel_state = TEL_FAILED; return;
    }
    EFI_GUID tcp_guid = EFI_TCP4_PROTOCOL_GUID;
    if (bs->HandleProtocol(ListenHandle, &tcp_guid, (void**)&ListenTcp) != EFI_SUCCESS) {
        tel_state = TEL_FAILED; return;
    }

    // Configure as listener on port 2323
    EFI_TCP4_CONFIG_DATA config;
    tel_memset(&config, 0, sizeof(config));
    config.TypeOfService = 0;
    config.TimeToLive = 64;
    config.AccessPoint.UseDefaultAddress = true;
    config.AccessPoint.StationPort = 2323;
    config.AccessPoint.ActiveFlag = false; // passive (listen)
    config.ControlOption = NULL;

    EFI_STATUS st2 = ListenTcp->Configure(ListenTcp, &config);
    if (st2 != EFI_SUCCESS) {
        tel_state = TEL_FAILED; return;
    }

    // Create events for async operations
    bs->CreateEvent(0, 0, listen_callback, NULL, &listen_event);
    bs->CreateEvent(0, 0, rx_callback, NULL, &rx_event);
    bs->CreateEvent(0, 0, tx_callback, NULL, &tx_event);

    listen_token.CompletionToken.Event = listen_event;
    rx_token.CompletionToken.Event = rx_event;
    tx_token.CompletionToken.Event = tx_event;

    // Start listening
    listen_done = false;
    ListenTcp->Accept(ListenTcp, &listen_token);
    tel_state = TEL_LISTENING;
}

void telnet_poll(void) {
    if (tel_state == TEL_FAILED || tel_state == TEL_INIT) return;

    // Poll the TCP stack
    if (ListenTcp) ListenTcp->Poll(ListenTcp);
    if (ClientTcp) ClientTcp->Poll(ClientTcp);

    switch (tel_state) {
    case TEL_LISTENING:
        if (listen_done) {
            listen_done = false;
            if (listen_token.CompletionToken.Status == EFI_SUCCESS) {
                // Got a connection!
                ClientHandle = listen_token.NewChildHandle;
                EFI_GUID tcp_guid = EFI_TCP4_PROTOCOL_GUID;
                TBS->HandleProtocol(ClientHandle, &tcp_guid, (void**)&ClientTcp);
                if (ClientTcp) {
                    tel_send("\r\ndEFIant OS Telnet Server\r\nPassword: ");
                    tel_input_len = 0;
                    tel_state = TEL_AUTH;
                    tel_start_rx();
                }
            } else {
                // Accept failed, retry
                ListenTcp->Accept(ListenTcp, &listen_token);
            }
        }
        break;

    case TEL_AUTH:
    case TEL_CONNECTED:
        if (rx_done && rx_pending) {
            rx_done = false;
            rx_pending = false;
            if (rx_token.CompletionToken.Status == EFI_SUCCESS && rx_token.Packet.RxData) {
                int len = rx_token.Packet.RxData->FragmentTable[0].FragmentLength;
                char *data = rx_token.Packet.RxData->FragmentTable[0].FragmentBuffer;

                for (int i = 0; i < len; i++) {
                    char c = data[i];

                    // Skip telnet IAC sequences (0xFF ...)
                    if ((uint8_t)c == 0xFF) { i += 2; continue; }
                    if (c == '\0') continue;

                    if (c == '\r' || c == '\n') {
                        if (tel_state == TEL_AUTH) {
                            tel_input[tel_input_len] = 0;
                            if (tel_strcmp(tel_input, tel_password) == 0) {
                                tel_send("\r\nWelcome to dEFIant OS!\r\n");
                                tel_send("Type 'help' for commands.\r\n");
                                tel_send("dEFIant> ");
                                tel_state = TEL_CONNECTED;
                            } else {
                                tel_send("\r\nWrong password.\r\nPassword: ");
                            }
                            tel_input_len = 0;
                        } else {
                            tel_send("\r\n");
                            tel_exec_cmd();
                        }
                    } else if (c == 127 || c == 8) { // backspace/delete
                        if (tel_input_len > 0) {
                            tel_input_len--;
                            if (tel_state == TEL_CONNECTED) tel_send("\b \b");
                        }
                    } else if (c >= 32 && tel_input_len < 254) {
                        tel_input[tel_input_len++] = c;
                        // Echo for connected mode, stars for auth
                        if (tel_state == TEL_CONNECTED) {
                            char echo[2] = { c, 0 };
                            tel_send(echo);
                        } else {
                            tel_send("*");
                        }
                    }
                }
            }
            // Continue receiving
            if (tel_state == TEL_AUTH || tel_state == TEL_CONNECTED) {
                tel_start_rx();
            }
        }
        break;

    default:
        break;
    }
}
