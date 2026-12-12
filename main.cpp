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
#include <atomic>

using namespace std;

// TODO: (in the far future) investigate double buffering caused by the device buffer and the reader buffer

thread readerThread; // this will capture the data and place it in memory
thread writerThread; // this will write a memory buffer to disk

atomic<bool> recording{false}; // TODO: the reader thread could read one extra duration, even after the recording was paused

#define RECORD_BEFORE_WRITING_SECONDS 5
#define UNITS_PER_SECOND 10000000
#define UNITS_PER_MILLI (UNITS_PER_SECOND / 1000)

const CLSID CLSID_MMDeviceEnumerator = __uuidof(MMDeviceEnumerator);
const IID IID_IMMDeviceEnumerator = __uuidof(IMMDeviceEnumerator);
const IID IID_IAudioClient = __uuidof(IAudioClient);
const IID IID_IAudioCaptureClient = __uuidof(IAudioCaptureClient);

IAudioClient *pAudioClient;
IAudioCaptureClient *pCaptureClient;
void setUpRecording();
void startRecording();
double actualDuration; // in ms

WAVEFORMATEX *pWfx;
BYTE *buffer1, *buffer2;
BYTE *readBuffer, *writeBuffer;
UINT32 buffersSize;

HHOOK keyboardHook;
LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

int main() {
    setUpRecording();

    buffersSize = 2 * pWfx->nAvgBytesPerSec;
    buffer1 = new BYTE[buffersSize];
    buffer2 = new BYTE[buffersSize];
    readBuffer = buffer1;
    writeBuffer = buffer2;

    readerThread = thread(startRecording);
    writerThread = thread(writeWorker);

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

    delete[] buffer1;
    delete[] buffer2;

    readerThread.join();
    writerThread.join();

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
    rc = pEnumerator->GetDefaultAudioEndpoint(EDataFlow::eRender, ERole::eConsole, &pDevice);
    checkError(rc);

    rc = pDevice->Activate(IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&pAudioClient);
    checkError(rc);

    rc = pAudioClient->GetMixFormat(&pWfx);
    checkError(rc);

    rc = pAudioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, UNITS_PER_SECOND, 0, pWfx, NULL);
    checkError(rc);

    UINT32 audioBufferSize; // NOTE: size in audio frames, not bytes
    rc = pAudioClient->GetBufferSize(&audioBufferSize);
    checkError(rc);

    rc = pAudioClient->GetService(IID_IAudioCaptureClient, (void**)(&pCaptureClient));
    checkError(rc);

    actualDuration = (double) UNITS_PER_SECOND * audioBufferSize / pWfx->nSamplesPerSec / UNITS_PER_MILLI;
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
                bool state = recording.load();

                if (state == true) {
                    recording.store(false);
                    printf("Paused\n");
                }
                else {
                    recording.store(true);
                }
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

void writeWorker() {

}

void startRecording() {
    pAudioClient->Start();

    cout << "Started recording\n";

    while (true) {
        // TODO: replace spinlock
        while (recording.load() == false);
        Sleep(actualDuration / 2);

        UINT32 packetLength;
        auto rc = pCaptureClient->GetNextPacketSize(&packetLength);
        checkError(rc);

        UINT32 readIndex = 0;

        while (packetLength != 0) {
            BYTE *rawData;
            UINT32 numFrames;
            DWORD flags;
            rc = pCaptureClient->GetBuffer(&rawData, &numFrames, &flags, NULL, NULL);
            checkError(rc);

            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                memset(readBuffer + readIndex, 0, numFrames * pWfx->nBlockAlign);
            }
            else {
                memcpy(readBuffer + readIndex, rawData, numFrames * pWfx->nBlockAlign);
            }

            readIndex += numFrames * pWfx->nBlockAlign;

            rc = pCaptureClient->ReleaseBuffer(numFrames);
            checkError(rc);
            rc = pCaptureClient->GetNextPacketSize(&packetLength);
            checkError(rc);
        }

        cout << "Time to write\n";
    }

    // TODO: get to this
    cout << "Stopped recording\n";

    pAudioClient->Stop();
}