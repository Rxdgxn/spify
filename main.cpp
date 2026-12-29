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
#include <semaphore>
#include <barrier>

using namespace std;

thread readerThread; // this will capture the data and place it in memory
thread writerThread; // this will write a memory buffer to disk

counting_semaphore beginWriting(0);
counting_semaphore beginRecording(0);
barrier syncPointAfterBurst(2);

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
void writeWorker();
double actualDuration; // in ms

WAVEFORMATEX *pWfx;
BYTE *buffer1, *buffer2;
BYTE *readBuffer, *writeBuffer;
UINT32 buffersSize;
UINT32 burstLength = -1; // for the worker thread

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
    auto rc = CoInitialize(NULL);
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

    if (pWfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto ext = (WAVEFORMATEXTENSIBLE*)pWfx;
        if (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) {
            pWfx->wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        }
    }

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
                if (recording) {
                    recording = false;
                    printf("Paused\n");
                }
                else {
                    recording = true;
                    beginRecording.release();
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
    int iteration = 0;

    while (true) {
        iteration++;
        // TODO: improve this
        string name = "output" + to_string(iteration) + ".wav";
        ofstream out(name, ios::binary);

        UINT32 dataSize = 0;
        UINT32 blocSize = 0x10;
        UINT16 bytePerBlock = pWfx->nChannels * pWfx->wBitsPerSample / 8;

        out.write("RIFF", 4);
        out.write("____", 4);
        out.write("WAVE", 4);

        out.write("fmt ", 4);
        out.write((const char*)&blocSize, 4);
        out.write((const char*)&pWfx->wFormatTag, 2);
        out.write((const char*)&pWfx->nChannels, 2);
        out.write((const char*)&pWfx->nSamplesPerSec, 4);
        out.write((const char*)&pWfx->nAvgBytesPerSec, 4);
        out.write((const char*)&bytePerBlock, 2);
        out.write((const char*)&pWfx->wBitsPerSample, 2);
        out.write("data", 4);
        out.write("____", 4);

        syncPointAfterBurst.arrive_and_wait();

        while (true) {
            beginWriting.acquire();

            if (burstLength == -1) {
                break;
            }
            
            // NOTE: this should be fine, as ofstream uses buffering
            out.write((const char*)writeBuffer, burstLength);
            dataSize += burstLength;

            syncPointAfterBurst.arrive_and_wait();
        }

        UINT32 fileSize = dataSize + 36;

        out.seekp(4);
        out.write((const char *)&fileSize, 4);

        out.seekp(40);
        out.write((const char *)&dataSize, 4);

        out.close();
    }
}

void startRecording() {
    pAudioClient->Start();

    cout << "Started recording\n";

    while (true) {
        Sleep(actualDuration / 2);

        if (recording == false) {
            if (burstLength != -1) {
                syncPointAfterBurst.arrive_and_wait();
                burstLength = -1; // NOTE: this assumes that the writer thread will be awakened and will break of the loop, before another recording begins and so burstLength is rewritten (which is reasonable enough)
                beginWriting.release();
            }

            beginRecording.acquire();
        };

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

            memcpy(readBuffer + readIndex, rawData, numFrames * pWfx->nBlockAlign);
            readIndex += numFrames * pWfx->nBlockAlign;

            rc = pCaptureClient->ReleaseBuffer(numFrames);
            checkError(rc);
            rc = pCaptureClient->GetNextPacketSize(&packetLength);
            checkError(rc);
        }

        if (readIndex == 0) {
            memset(readBuffer, 0, pWfx->nAvgBytesPerSec / 2);
            readIndex = pWfx->nAvgBytesPerSec / 2;
        }

        syncPointAfterBurst.arrive_and_wait();
        burstLength = readIndex;
        swap(readBuffer, writeBuffer);
        beginWriting.release();
    }

    // TODO: get to this
    cout << "Stopped recording\n";

    pAudioClient->Stop();
}