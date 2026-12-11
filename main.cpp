#include <iostream>
#include <fstream>
#include <mmdeviceapi.h>
#include <Audioclient.h>
#include <Windows.h>
#include <winerror.h>
#include <vector>
#include <thread>
#include <string>
#include <comdef.h>

using namespace std;

// TODO: (in the far future) investigate double buffering caused by the device buffer and the reader buffer

thread readerThread; // this will capture the data and place it in memory
thread writerThread; // this will write a memory buffer to disk

#define RECORD_BEFORE_WRITING_SECONDS 5
#define UNITS_PER_SECOND 10000000
#define UNITS_PER_MILI (UNITS_PER_SECOND / 1000)

const CLSID CLSID_MMDeviceEnumerator = __uuidof(MMDeviceEnumerator);
const IID IID_IMMDeviceEnumerator = __uuidof(IMMDeviceEnumerator);
const IID IID_IAudioClient = __uuidof(IAudioClient);
const IID IID_IAudioCaptureClient = __uuidof(IAudioCaptureClient);

IAudioClient *pAudioClient;
IAudioCaptureClient *pCaptureClient;
void setUpRecording();

HHOOK keyboardHook;
LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

int main() {
    setUpRecording();

    // TODO: start worker threads

    keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, nullptr, 0);
    if (keyboardHook == nullptr) {
        cout << "Couldn't set up the keyboard hook\n";
        exit(-1);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return 0;
}

inline void checkError(HRESULT rc) {
    if (rc == S_OK) {
        return;
    }

    _com_error err(rc);
    auto msg = (const char*)err.ErrorMessage(); // TODO: this is quite a terrible fix
    cout << msg << endl;
    exit(-1);
}

void setUpRecording() {
    auto rc = CoInitialize(NULL); // TODO: this might need to also be called on the reader thread
    checkError(rc);

    IMMDeviceEnumerator *pEnumerator;
    rc = CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void**)&pEnumerator);
    checkError(rc);

    IMMDevice *pDevice;
    rc = pEnumerator->GetDefaultAudioEndpoint(EDataFlow::eCapture, ERole::eConsole, &pDevice);
    checkError(rc);

    rc = pDevice->Activate(IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&pAudioClient);
    checkError(rc);

    WAVEFORMATEX *pWfx;
    rc = pAudioClient->GetMixFormat(&pWfx);
    checkError(rc);
    const DWORD FREQUENCY = pWfx->nSamplesPerSec;

    rc = pAudioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, RECORD_BEFORE_WRITING_SECONDS * UNITS_PER_SECOND, 0, pWfx, NULL);
    checkError(rc);

    const int audioFrameSize = pWfx->nChannels * pWfx->wBitsPerSample / 8; // NOTE: size in bytes
    uint32_t audioBufferSize; // NOTE: size in audio frames, not bytes
    rc = pAudioClient->GetBufferSize(&audioBufferSize);
    checkError(rc);

    rc = pAudioClient->GetService(IID_IAudioCaptureClient, (void**)(&pCaptureClient));
    checkError(rc);
}

LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    static bool ctrl = false, alt = false;
    auto kb = (KBDLLHOOKSTRUCT*)lParam;

    if (nCode == HC_ACTION) {
        if (wParam == WM_SYSKEYDOWN || wParam == WM_KEYDOWN) {
            if (kb->vkCode == VK_LCONTROL) {
                ctrl = true;
            }
            else if (kb->vkCode == VK_LMENU) {
                alt = true;
            }
            else if (kb->vkCode == 'R' && ctrl && alt) {
                cout << "Recording started\n";
            }
        }
        else if (wParam == WM_SYSKEYUP || wParam == WM_KEYUP) {
            if (kb->vkCode == VK_LCONTROL) {
                ctrl = false;
            }
            else if (kb->vkCode == VK_LMENU) {
                alt = false;
            }
        }
    }

    return CallNextHookEx(keyboardHook, nCode, wParam, lParam);
}

void writeWorker(BYTE *data, uint32_t size) {

}