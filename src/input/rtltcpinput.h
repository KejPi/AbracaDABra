/*
 * This file is part of the AbracaDABra project
 *
 * MIT License
 *
 * Copyright (c) 2019-2026 Petr Kopecky <xkejpi (at) gmail (dot) com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef RTLTCPINPUT_H
#define RTLTCPINPUT_H

// clang-format off
// keep order of includes for Windows
#include <QObject>
#include <QTcpSocket>
#include <QThread>
#include <QMutex>
#include <QQueue>
#include <QTimer>
#include <atomic>
#include <rtl-sdr.h>
#include "inputdevice.h"

#define RTLTCP_CHUNK_SIZE (INPUT_CHUNK_IQ_SAMPLES * 2 * sizeof(uint8_t))  // 64ms of IQ samples at 2048 kHz

#define RTLTCP_DOC_ENABLE 1          // enable DOC
#define RTLTCP_AGC_ENABLE 1          // enable AGC
#define RTLTCP_START_COUNTER_INIT 2  // init value of the counter used to reset buffer after tune
#define RTLTCP_START_COUNTER_FILL_BUFFER (16)  // number of input buffers to fill before emitting data after tune

#define RTLTCP_AGC_LEVEL_MAX_DEFAULT 105

#define RTLTCP_CONNECTION_TIMEOUT_SEC 10
#define RTLTCP_CONNECTION_TIMEOUT_MSEC (RTLTCP_CONNECTION_TIMEOUT_SEC * 1000)

// socket
#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>

#else

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#define SOCKET int
#define INVALID_SOCKET (-1)
#endif
// clang-format on

class RtlTcpWorker : public QThread
{
    Q_OBJECT
public:
    explicit RtlTcpWorker(const QString &address, int port, bool useNativeSocket, QObject *parent = nullptr);
    void captureIQ(bool ena);
    void startStopRecording(bool ena);
    void setDocEnable(bool ena);
    bool isRunning();
    void writeData(const QByteArray &data);
    void requestStop();

protected:
    void run() override;

signals:
    void agcLevel(float level);
    void recordBuffer(const uint8_t *buf, uint32_t len);
    void dataReady();
    void serverInfo(uint32_t tunerType, uint32_t tunerGainCount);
    void errorOccurred(QAbstractSocket::SocketError socketError);

private:
    QString m_address;
    int m_port;
    bool m_useNativeSocket;
    SOCKET m_sock = INVALID_SOCKET;
    QMutex m_commandMutex;
    QQueue<QByteArray> m_commandQueue;
    std::atomic<bool> m_stopRequested;
    std::atomic<bool> m_isRecording;
    std::atomic<bool> m_enaCaptureIQ;
    std::atomic<bool> m_watchdogFlag;
    std::atomic<bool> m_docEnableFlag;
    std::atomic<int8_t> m_captureStartCntr;
    int_fast8_t m_bufferFillCntr;
    float m_uint2float[256];

    // DOC memory
    float m_dcI = 0.0;
    float m_dcQ = 0.0;
#if (RTLTCP_DOC_ENABLE > 0)
    constexpr static const float m_doc_c = 0.05;
#endif

    // AGC memory
    float m_agcLevel = 0.0;
    int m_agcLevelEmitCntr = 0;
#if (RTLTCP_AGC_ENABLE > 0)
    constexpr static const float m_agcLevel_catt = 0.1;
    constexpr static const float m_agcLevel_crel = 0.00005;
#endif

    // input buffer
    uint8_t m_bufferIQ[RTLTCP_CHUNK_SIZE];
    void processInputData(unsigned char *buf, uint32_t len);
    void flushCommandQueue(SOCKET &socket);
    void flushCommandQueue(QTcpSocket &socket);
    void runNativeSocket();
    void runQtSocket();
};

class RtlTcpInput : public InputDevice
{
    Q_OBJECT

    enum class RtlTcpCommand
    {
        SET_FREQ = 0x01,
        SET_SAMPLE_RATE = 0x02,
        SET_GAIN_MODE = 0x03,
        SET_GAIN = 0x04,
        SET_FREQ_CORR = 0x05,
        SET_IF_GAIN = 0x06,
        SET_TEST_MODE = 0x07,
        SET_AGC_MODE = 0x08,
        SET_DIRECT_SAMPLING = 0x09,
        SET_OFFSET_TUNING = 0x0A,
        SET_RTL_XTAL_FREQ = 0x0B,
        SET_TUNER_XTAL_FREQ = 0x0C,
        SET_GAIN_IDX = 0x0D,
        SET_BIAS_TEE = 0x0E,
        SET_BANDWIDTH = 0x40  // supported only by some servers
    };

    /* taken from rtlsdr_get_tuner_gains() implementation */
    /* all gain values are expressed in tenths of a dB */
    static const int e4k_gains[];
    static const int e4k_gains_olddab[];
    static const int fc0012_gains[];
    static const int fc0013_gains[];
    static const int fc2580_gains[];
    static const int r82xx_gains[];
    static const int r82xx_gains_olddab[];
    static const int unknown_gains[];

public:
    explicit RtlTcpInput(bool useNativeSocket = true, QObject *parent = nullptr);
    ~RtlTcpInput();
    bool openDevice(const QVariant &hwId = QVariant(), bool fallbackConnection = true) override;
    void tune(uint32_t frequency) override;
    InputDevice::Capabilities capabilities() const override { return LiveStream | Recording | RfLevel; }
    void setTcpIp(const QString &address, int port, bool controlSockEna);
    void setGainMode(RtlGainMode gainMode, int gainIdx = 0);
    void setAgcLevelMax(float agcLevelMax);
    void setBW(uint32_t bw) override;
    void setPPM(float ppm) override;
    void setRfLevelOffset(float offset) override { m_rfLevelOffset = offset; }
    void setDAGC(bool ena);
    void setDocEna(bool ena);
    void startStopRecording(bool start) override;
    QList<float> getGainList() const;

private:
    uint32_t m_frequency;
    uint32_t m_bandwidth;
    QString m_address;
    int m_port;
    QTcpSocket *m_controlSocket;
    bool m_controlSocketEna;
    bool m_haveControlSocket;
    bool m_useNativeSocket;

    RtlTcpWorker *m_worker;
    QTimer m_watchdogTimer;
    RtlGainMode m_gainMode = RtlGainMode::Undefined;
    int m_gainIdx;
    QList<int> *m_gainList;
    float m_agcLevelMax;
    float m_agcLevelMin;
    QList<float> *m_agcLevelMinFactorList;
    int m_levelCalcCntr;
    float m_ppm;
    float m_deviceGain = 0.0;
    float m_rfLevelOffset;
    bool m_docEna = true;

    void resetAgc();

    void onServerInfo(uint32_t tunerType, uint32_t tunerGainCount);

    // private function
    // gain is set from outside using setGainMode() function
    void setGain(int gainIdx);

    // used by worker
    void onAgcLevel(float agcLevel);

    void sendCommand(const RtlTcpCommand &cmd, uint32_t param);
    void onReadThreadStopped();
    void onStreamSocketError(QAbstractSocket::SocketError e);
    void onWatchdogTimeout();

    void initControlSocket();
    void readControlSocketData();
};

#endif  // RTLTCPINPUT_H
