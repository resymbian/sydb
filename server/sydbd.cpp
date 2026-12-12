// sydbd: the on-phone half of sydb, an adb-like bridge for Symbian phones.
//
// Plain EXE, no window group, no active scheduler (everything blocks on the link). One request is
// one JSON object per line; replies are one JSON object per line. Binary payloads (pull, push,
// screenshot) follow their JSON header as raw bytes.
//
// Transports:
//   tcp     RSocket listener (default port 5555); the physical phone's Wi-Fi path
//   serial  RBusDevComm unit 1; the qembian virtual E51's second UART (a unix socket on the host)
//
// Configuration: C:\data\sydbd.ini (key=value lines: transport=tcp|serial, port=5555, serial=1),
// overridden by command line switches --tcp[=PORT], --serial[=UNIT], --port=PORT.
//
// Protocol: docs/protocol.md. Build: server/build.sh.
#include <e32base.h>
#include <e32debug.h>
#include <e32hal.h>
#include <f32file.h>
#include <d32comm.h>
#include <w32std.h>
#include <fbs.h>
#include <hal.h>
#include <random.h>
#include <es_sock.h>
#include <in_sock.h>
#include <in_iface.h>
#include <bt_sock.h>
#include <centralrepository.h>
#include <btserversdkcrkeys.h>
// Avkon's global confirmation query, declared directly instead of including
// <aknglobalconfirmationquery.h>: that header pulls in the whole query-dialog
// implementation, which needs C++ exceptions that the GCCE 3.4.3 runtime here
// does not ship. Only these symbols are used; their names and the enum type
// match the S60 3rd FP1 ABI.
class CAknQueryDialog
	{
public:
	enum TTone { ENoTone = 0 };
	};

class CAknGlobalConfirmationQuery
	{
public:
	IMPORT_C static CAknGlobalConfirmationQuery* NewL();
	IMPORT_C static CAknGlobalConfirmationQuery* NewLC();
	IMPORT_C ~CAknGlobalConfirmationQuery();
	IMPORT_C void ShowConfirmationQueryL(TRequestStatus& aStatus,
			const TDesC& aPrompt, TInt aSoftkeys, TInt aAnimation,
			const TDesC& aImageFile, TInt aImageId, TInt aImageMaskId,
			CAknQueryDialog::TTone aTone, TBool aDismissWithAllKeys);
	IMPORT_C void CancelConfirmationQuery();
	};

static const TInt KSoftkeysYesNo = 0x8cc0024;	// R_AVKON_SOFTKEYS_YES_NO
static const TInt KSoftkeyYes = 3005;		// EAknSoftkeyYes

#define P(fmt, ...) RDebug::Printf("SYDBD: " fmt, ##__VA_ARGS__)


static const char KVersion[] = "0.2.11";
_LIT(KLogPath, "C:\\data\\sydbd.log");
static const TInt KLogMaxBytes = 65536;
// Pause between attempts to bring Bluetooth back when it is off.
static const TInt KBtRetryMicros = 5000000;
// How often a waiting Accept checks that Bluetooth is still powered.
static const TInt KBtPollMicros = 2000000;

// Bluetooth radio state from the BT engine's central repository (public SDK key,
// btserversdkcrkeys.h): 1 on, 0 off, -1 cannot tell. The socket layer does not
// report a switched-off radio in any dependable way, so errors alone are not enough.
// CRepository::NewL leaves when the store is missing, and this build has no TRAP,
// so the store's ROM file is checked first; every E51 ROM carries it.
static TInt BtPowerState(RFs& aFs)
	{
	TEntry e;
	if (aFs.Entry(_L("Z:\\private\\10202be9\\10204da9.txt"), e) != KErrNone)
		return -1;
	CRepository* repo = CRepository::NewL(KCRUidBluetoothPowerState);
	TInt v = 0;
	TInt r = repo->Get(KBTPowerState, v);
	delete repo;
	if (r != KErrNone)
		return -1;
	return v == EBTPowerOn ? 1 : 0;
	}
static const TInt KMaxLine = 8192;
static const TInt KMaxFields = 16;
static const TInt KChunk = 4096;

// ------------------------------------------------------------------------------------------------
// small helpers

static TUint32 gCrcTable[256];
static void CrcInit()
	{
	for (TUint32 i = 0; i < 256; i++)
		{
		TUint32 c = i;
		for (TInt k = 0; k < 8; k++)
			c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		gCrcTable[i] = c;
		}
	}
// ------------------------------------------------------------------------------------------------
// SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104): the auth proof, no extra library needed

static const TUint32 KSha256K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

struct TSha256
	{
	TUint32 iH[8];
	TUint8 iBuf[64];
	TInt iBufLen;
	TUint64 iBits;
	};

static inline TUint32 Ror32(TUint32 x, TInt n) { return (x >> n) | (x << (32 - n)); }

static void Sha256Init(TSha256& s)
	{
	static const TUint32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
	                             0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	Mem::Copy(s.iH, h, sizeof(h));
	Mem::FillZ(s.iBuf, sizeof(s.iBuf));
	s.iBufLen = 0;
	s.iBits = 0;
	}

static void Sha256Block(TSha256& s, const TUint8* p)
	{
	TUint32 w[64];
	for (TInt i = 0; i < 16; i++)
		w[i] = ((TUint32)p[4*i] << 24) | ((TUint32)p[4*i+1] << 16) | ((TUint32)p[4*i+2] << 8) | p[4*i+3];
	for (TInt i = 16; i < 64; i++)
		{
		TUint32 x = w[i-15], y = w[i-2];
		w[i] = w[i-16] + (Ror32(x,7) ^ Ror32(x,18) ^ (x >> 3))
		      + w[i-7] + (Ror32(y,17) ^ Ror32(y,19) ^ (y >> 10));
		}
	TUint32 a = s.iH[0], b = s.iH[1], c = s.iH[2], d = s.iH[3];
	TUint32 e = s.iH[4], f = s.iH[5], g = s.iH[6], h = s.iH[7];
	for (TInt i = 0; i < 64; i++)
		{
		TUint32 t1 = h + (Ror32(e,6) ^ Ror32(e,11) ^ Ror32(e,25)) + ((e & f) ^ (~e & g)) + KSha256K[i] + w[i];
		TUint32 t2 = (Ror32(a,2) ^ Ror32(a,13) ^ Ror32(a,22)) + ((a & b) ^ (a & c) ^ (b & c));
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
		}
	s.iH[0] += a; s.iH[1] += b; s.iH[2] += c; s.iH[3] += d;
	s.iH[4] += e; s.iH[5] += f; s.iH[6] += g; s.iH[7] += h;
	}

static void Sha256Update(TSha256& s, const TUint8* p, TInt aLen)
	{
	s.iBits += (TUint64)aLen * 8;
	while (aLen > 0)
		{
		TInt n = 64 - s.iBufLen;
		if (n > aLen)
			n = aLen;
		Mem::Copy(s.iBuf + s.iBufLen, p, n);
		s.iBufLen += n;
		p += n;
		aLen -= n;
		if (s.iBufLen == 64)
			{
			Sha256Block(s, s.iBuf);
			s.iBufLen = 0;
			}
		}
	}

static void Sha256Final(TSha256& s, TUint8* aOut)
	{
	TUint64 bits = s.iBits;
	s.iBuf[s.iBufLen++] = 0x80;
	if (s.iBufLen > 56)
		{
		while (s.iBufLen < 64) s.iBuf[s.iBufLen++] = 0;
		Sha256Block(s, s.iBuf);
		s.iBufLen = 0;
		}
	while (s.iBufLen < 56) s.iBuf[s.iBufLen++] = 0;
	for (TInt i = 7; i >= 0; i--)
		s.iBuf[s.iBufLen++] = (TUint8)(bits >> (i * 8));
	Sha256Block(s, s.iBuf);
	for (TInt i = 0; i < 8; i++)
		{
		aOut[4*i]   = (TUint8)(s.iH[i] >> 24);
		aOut[4*i+1] = (TUint8)(s.iH[i] >> 16);
		aOut[4*i+2] = (TUint8)(s.iH[i] >> 8);
		aOut[4*i+3] = (TUint8)s.iH[i];
		}
	Mem::FillZ(&s, sizeof(s));
	}

static void HmacSha256(const TDesC8& aKey, const TDesC8& aData, TUint8* aOut)
	{
	TUint8 k[64];
	Mem::FillZ(k, sizeof(k));
	if (aKey.Length() > 64)
		{
		TSha256 t;
		Sha256Init(t);
		Sha256Update(t, aKey.Ptr(), aKey.Length());
		Sha256Final(t, k);
		}
	else
		Mem::Copy(k, aKey.Ptr(), aKey.Length());
	TUint8 ipad[64], opad[64], inner[32];
	for (TInt i = 0; i < 64; i++)
		{
		ipad[i] = k[i] ^ 0x36;
		opad[i] = k[i] ^ 0x5c;
		}
	TSha256 s;
	Sha256Init(s);
	Sha256Update(s, ipad, 64);
	Sha256Update(s, aData.Ptr(), aData.Length());
	Sha256Final(s, inner);
	Sha256Init(s);
	Sha256Update(s, opad, 64);
	Sha256Update(s, inner, 32);
	Sha256Final(s, aOut);
	Mem::FillZ(k, sizeof(k));
	Mem::FillZ(ipad, sizeof(ipad));
	Mem::FillZ(opad, sizeof(opad));
	}

static TInt HexVal(TText c)
	{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
	}

static TInt HexToBin(const TDesC8& aIn, TDes8& aOut)
	{
	if (aIn.Length() == 0 || (aIn.Length() & 1))
		return KErrArgument;
	aOut.SetLength(0);
	for (TInt i = 0; i < aIn.Length(); i += 2)
		{
		TInt hi = HexVal((TText)aIn[i]);
		TInt lo = HexVal((TText)aIn[i + 1]);
		if (hi < 0 || lo < 0)
			return KErrArgument;
		if (aOut.Length() >= aOut.MaxLength())
			return KErrOverflow;
		aOut.Append((TUint8)((hi << 4) | lo));
		}
	return KErrNone;
	}

static void BinToHex(const TDesC8& aIn, TDes8& aOut)
	{
	static const char hd[] = "0123456789abcdef";
	aOut.SetLength(0);
	for (TInt i = 0; i < aIn.Length(); i++)
		{
		if (aOut.Length() + 2 > aOut.MaxLength())
			return;
		aOut.Append((TUint8)hd[(aIn[i] >> 4) & 15]);
		aOut.Append((TUint8)hd[aIn[i] & 15]);
		}
	}

static TBool HexEqualCI(const TDesC8& a, const TDesC8& b)
	{
	if (a.Length() != b.Length() || a.Length() == 0)
		return EFalse;
	TUint8 diff = 0;
	for (TInt i = 0; i < a.Length(); i++)
		{
		TText x = (TText)a[i], y = (TText)b[i];
		if (x >= 'A' && x <= 'F') x = (TText)(x - 'A' + 'a');
		if (y >= 'A' && y <= 'F') y = (TText)(y - 'A' + 'a');
		diff |= (TUint8)(x ^ y);
		}
	return diff == 0;
	}

static TBool Has(const TDesC8& aHay, const char* aNeedle)
	{
	TPtrC8 n((const TUint8*)aNeedle);
	return aHay.Find(n) >= 0;
	}

static void RandomBytes(TDes8& aOut)
	{
	aOut.SetLength(aOut.MaxLength());
	TRandom::Random(aOut);
	}

static TUint32 Crc(TUint32 aCrc, const TUint8* aP, TInt aLen)
	{
	TUint32 c = ~aCrc;
	while (aLen-- > 0)
		c = gCrcTable[(c ^ *aP++) & 0xff] ^ (c >> 8);
	return ~c;
	}

// UTF-8 to UTF-16. Returns KErrOverflow when the output does not fit; bad input becomes U+FFFD.
static TInt Utf8ToUtf16(const TDesC8& aIn, TDes& aOut)
	{
	aOut.Zero();
	for (TInt i = 0; i < aIn.Length(); )
		{
		TUint c = aIn[i++];
		TUint cp;
		if (c < 0x80)
			cp = c;
		else if ((c & 0xE0) == 0xC0)
			cp = (i >= aIn.Length()) ? 0xFFFD : (((c & 0x1F) << 6) | (aIn[i++] & 0x3F));
		else if ((c & 0xF0) == 0xE0)
			{
			if (i + 1 >= aIn.Length()) { cp = 0xFFFD; i = aIn.Length(); }
			else { cp = ((c & 0x0F) << 12) | ((aIn[i] & 0x3F) << 6) | (aIn[i + 1] & 0x3F); i += 2; }
			}
		else if ((c & 0xF8) == 0xF0)
			{
			if (i + 2 >= aIn.Length()) { cp = 0xFFFD; i = aIn.Length(); }
			else
				{
				cp = ((c & 0x07) << 18) | ((aIn[i] & 0x3F) << 12) | ((aIn[i + 1] & 0x3F) << 6) | (aIn[i + 2] & 0x3F);
				i += 3;
				}
			}
		else
			cp = 0xFFFD;
		if (cp >= 0x10000)
			{
			if (aOut.Length() + 2 > aOut.MaxLength()) return KErrOverflow;
			cp -= 0x10000;
			aOut.Append((TUint16)(0xD800 + (cp >> 10)));
			aOut.Append((TUint16)(0xDC00 + (cp & 0x3FF)));
			}
		else
			{
			if (aOut.Length() + 1 > aOut.MaxLength()) return KErrOverflow;
			aOut.Append((TUint16)cp);
			}
		}
	return KErrNone;
	}

// Append a JSON string body (no surrounding quotes): ASCII kept, the rest \uXXXX escaped.
static void JsonEscapeInto(const TDesC& aIn, TDes8& aOut)
	{
	for (TInt i = 0; i < aIn.Length(); i++)
		{
		if (aOut.Length() + 12 >= aOut.MaxLength())
			break;
		TUint c = aIn[i];
		if (c == '"' || c == '\\')
			{ aOut.Append('\\'); aOut.Append((TUint8)c); }
		else if (c == 0x08) aOut.Append(_L8("\\b"));
		else if (c == 0x0c) aOut.Append(_L8("\\f"));
		else if (c == 0x0a) aOut.Append(_L8("\\n"));
		else if (c == 0x0d) aOut.Append(_L8("\\r"));
		else if (c == 0x09) aOut.Append(_L8("\\t"));
		else if (c >= 0x20 && c < 0x7f)
			aOut.Append((TUint8)c);
		else if (c >= 0x10000)
			{
			TUint v = c - 0x10000;
			aOut.AppendFormat(_L8("\\u%04x"), 0xD800 + (v >> 10));
			aOut.AppendFormat(_L8("\\u%04x"), 0xDC00 + (v & 0x3FF));
			}
		else
			aOut.AppendFormat(_L8("\\u%04x"), c);
		}
	}

// ------------------------------------------------------------------------------------------------
// link: the byte pipe under the protocol (serial or TCP)

class MLink
	{
public:
	virtual ~MLink() {}
	virtual TInt Read(TUint8* aBuf, TInt aMax) = 0;	// blocks; >0 bytes, or a negative error
	virtual TInt Write(const TDesC8& aData) = 0;		// all bytes or error
	virtual void Close() = 0;
	};

class CSerialLink : public MLink
	{
public:
	TInt Open(TInt aUnit);
	TInt Read(TUint8* aBuf, TInt aMax);
	TInt Write(const TDesC8& aData);
	void Close();
private:
	RBusDevComm iComm;
	TBuf8<512> iReadBuf;
	};

TInt CSerialLink::Open(TInt aUnit)
	{
	TInt r = User::LoadPhysicalDevice(_L("EUART"));
	TInt rl = User::LoadLogicalDevice(_L("ECOMM"));
	if ((r != KErrNone && r != KErrAlreadyExists) || (rl != KErrNone && rl != KErrAlreadyExists))
		P("LoadPhysicalDevice EUART -> %d, LoadLogicalDevice ECOMM -> %d (retrying)", r, rl);
	r = iComm.Open(aUnit);
	if (r != KErrNone)
		return r;
	TCommConfig cfg;
	iComm.Config(cfg);
	cfg().iRate = EBps115200;
	cfg().iDataBits = EData8;
	cfg().iStopBits = EStop1;
	cfg().iParity = EParityNone;
	cfg().iHandshake = 0;
	cfg().iTerminatorCount = 0;
	TInt sc = iComm.SetConfig(cfg);
	TInt sb = iComm.SetReceiveBufferLength(16384);
	P("SetConfig -> %d, SetReceiveBufferLength -> %d", sc, sb);
	return KErrNone;
	}

TInt CSerialLink::Read(TUint8* aBuf, TInt aMax)
	{
	TRequestStatus s;
	iReadBuf.Zero();
	iReadBuf.SetLength(0);
	iComm.Read(s, iReadBuf, 1);
	User::WaitForRequest(s);
	if (s.Int() != KErrNone)
		return s.Int();
	TInt n = iReadBuf.Length();
	if (n > aMax)
		n = aMax;
	Mem::Copy(aBuf, iReadBuf.Ptr(), n);
	return n;
	}

TInt CSerialLink::Write(const TDesC8& aData)
	{
	if (aData.Length() == 0)
		return KErrNone;
	TRequestStatus s;
	iComm.Write(s, aData);
	User::WaitForRequest(s);
	if (s.Int() != KErrNone)
		P("serial write %d -> %d", aData.Length(), s.Int());
	return s.Int();
	}

void CSerialLink::Close() { iComm.Close(); }

class CTcpLink : public MLink
	{
public:
	CTcpLink() : iSockServOpen(EFalse), iNetConnOpen(EFalse), iListenOpen(EFalse), iConnOpen(EFalse) {}
	TInt Open(TInt aPort);
	TInt ProbeSelf(TInt aPort);
	TInt Connect(TUint aAddr, TInt aPort);	// client side, for the loopback self test
	TInt Accept();			// blocks until a client connects
	TInt PeerName(TInetAddr& aAddr);
	void DropClient();
	TInt Read(TUint8* aBuf, TInt aMax);
	TInt Write(const TDesC8& aData);
	void Close();
private:
	RSocketServ iSockServ;
	RSocket iListen;
	RSocket iConn;
	TBool iSockServOpen, iNetConnOpen, iListenOpen, iConnOpen;
	RConnection iNetConn;
	};

TInt CTcpLink::Open(TInt aPort)
	{
	TInt r = iSockServ.Connect();
	if (r != KErrNone)
		return r;
	iSockServOpen = ETrue;
	if (iNetConn.Open(iSockServ) == KErrNone)
		{
		if (iNetConn.Start() == KErrNone)
			iNetConnOpen = ETrue;
		}
	r = iNetConnOpen
		? iListen.Open(iSockServ, KAfInet, KSockStream, KProtocolInetTcp, iNetConn)
		: iListen.Open(iSockServ, KAfInet, KSockStream, KProtocolInetTcp);
	if (r != KErrNone)
		return r;
	iListenOpen = ETrue;
	iListen.SetOpt(KSoReuseAddr, KSolInetIp, 1);
	TInetAddr addr;
	addr.SetAddress(KInetAddrAny);
	addr.SetPort(aPort);
	r = iListen.Bind(addr);
	if (r != KErrNone)
		return r;
	r = iListen.Listen(1);
	if (r != KErrNone)
		return r;
	P("listening on tcp port %d", aPort);
	return KErrNone;
	}

TInt CTcpLink::ProbeSelf(TInt aPort)
	{
	if (!iSockServOpen || !iListenOpen)
		return KErrNotReady;
	RSocket srvSide, cliSide;
	TInt r = srvSide.Open(iSockServ);
	if (r != KErrNone)
		return r;
	r = cliSide.Open(iSockServ, KAfInet, KSockStream, KProtocolInetTcp);
	if (r != KErrNone)
		{
		srvSide.Close();
		return r;
		}
	TRequestStatus acceptSt, connSt;
	iListen.Accept(srvSide, acceptSt);
	TInetAddr addr;
	addr.SetAddress(KInetAddrLoop);
	addr.SetPort(aPort);
	cliSide.Connect(addr, connSt);
	User::WaitForRequest(connSt);
	if (connSt.Int() == KErrNone)
		{
		User::WaitForRequest(acceptSt);
		r = acceptSt.Int();
		}
	else
		{
		iListen.CancelAccept();
		User::WaitForRequest(acceptSt);
		r = connSt.Int();
		}
	cliSide.Close();
	srvSide.Close();
	return r;
	}

TInt CTcpLink::Connect(TUint aAddr, TInt aPort)
	{
	TInt r = iSockServ.Connect();
	P("selftest: sock server -> %d", r);
	if (r != KErrNone)
		return r;
	iSockServOpen = ETrue;
	r = iConn.Open(iSockServ, KAfInet, KSockStream, KProtocolInetTcp);
	P("selftest: client socket -> %d", r);
	if (r != KErrNone)
		return r;
	iConnOpen = ETrue;
	TInetAddr addr;
	addr.SetAddress(aAddr);
	addr.SetPort(aPort);
	TRequestStatus s;
	iConn.Connect(addr, s);
	User::WaitForRequest(s);
	P("selftest: connect -> %d", s.Int());
	return s.Int();
	}

TInt CTcpLink::Accept()
	{
	if (iConnOpen)
		{
		iConn.Close();
		iConnOpen = EFalse;
		}
	// Accept needs a blank socket, i.e. one opened with the argumentless RSocket::Open()
	// (EAcceptTwice otherwise).
	TInt r = iConn.Open(iSockServ);
	if (r != KErrNone)
		return r;
	iConnOpen = ETrue;
	TRequestStatus s;
	iListen.Accept(iConn, s);
	User::WaitForRequest(s);
	if (s.Int() != KErrNone)
		return s.Int();
	iConnOpen = ETrue;
	P("client connected");
	iConn.SetOpt(KSOSendBuf, KSolInetIp, 16384);
	iConn.SetOpt(KSORecvBuf, KSolInetIp, 16384);
	return KErrNone;
	}

TInt CTcpLink::PeerName(TInetAddr& aAddr)
	{
	if (!iConnOpen)
		return KErrNotReady;
	iConn.RemoteName(aAddr);
	return KErrNone;
	}

void CTcpLink::DropClient()
	{
	if (iConnOpen)
		{
		iConn.Close();
		iConnOpen = EFalse;
		}
	}

TInt CTcpLink::Read(TUint8* aBuf, TInt aMax)
	{
	TRequestStatus s;
	TSockXfrLength len;
	TPtr8 p(aBuf, 0, aMax);
	iConn.RecvOneOrMore(p, 0, s, len);
	User::WaitForRequest(s);
	if (s.Int() != KErrNone)
		return s.Int();
	return p.Length();
	}

TInt CTcpLink::Write(const TDesC8& aData)
	{
	TInt o = 0;
	while (o < aData.Length())
		{
		TRequestStatus s;
		TSockXfrLength len;
		TPtrC8 p(aData.Mid(o));
		iConn.Send(p, 0, s, len);
		User::WaitForRequest(s);
		if (s.Int() != KErrNone)
			return s.Int();
		if (len() <= 0)
			return KErrGeneral;
		o += len();
		}
	return KErrNone;
	}

void CTcpLink::Close()
	{
	if (iConnOpen) { iConn.Close(); iConnOpen = EFalse; }
	if (iListenOpen) { iListen.Close(); iListenOpen = EFalse; }
	if (iNetConnOpen) { iNetConn.Close(); iNetConnOpen = EFalse; }
	if (iSockServOpen) { iSockServ.Close(); iSockServOpen = EFalse; }
	}

class CBtLink : public MLink
	{
public:
	CBtLink() : iSockServOpen(EFalse), iListenOpen(EFalse), iConnOpen(EFalse) {}
	TInt Open(TInt& aChannel);
	TInt Accept(RFs& aFs);
	void PeerName(TDes& aOut);
	void DropClient();
	TInt Read(TUint8* aBuf, TInt aMax);
	TInt Write(const TDesC8& aData);
	void Close();
private:
	RSocketServ iSockServ;
	RSocket iListen;
	RSocket iConn;
	TBool iSockServOpen, iListenOpen, iConnOpen;
	};

TInt CBtLink::Open(TInt& aChannel)
	{
	TInt r = iSockServ.Connect();
	if (r != KErrNone)
		return r;
	iSockServOpen = ETrue;
	r = iListen.Open(iSockServ, KBTAddrFamily, KSockStream, KRFCOMM);
	if (r != KErrNone)
		return r;
	iListenOpen = ETrue;

	TBTServiceSecurity sec;
	sec.SetAuthentication(EFalse);
	sec.SetEncryption(EFalse);
	sec.SetAuthorisation(EFalse);

	// Try preferred channel first, then scan 20..30 and 13..19 if KErrInUse (-14).
	TInt candidates[] = { aChannel, 22, 23, 24, 25, 26, 27, 28, 29, 30, 20, 21, 15, 16, 17, 18, 19 };
	TInt numCand = sizeof(candidates) / sizeof(candidates[0]);
	r = KErrInUse;
	for (TInt i = 0; i < numCand; i++)
		{
		TBTSockAddr addr;
		addr.SetPort(candidates[i]);
		addr.SetSecurity(sec);
		r = iListen.Bind(addr);
		if (r == KErrNone)
			{
			aChannel = candidates[i];
			break;
			}
		if (r != KErrInUse)
			return r;
		}
	if (r != KErrNone)
		return r;
	r = iListen.Listen(1);
	if (r != KErrNone)
		return r;
	P("listening on bt rfcomm ch %d", aChannel);
	return KErrNone;
	}

// Waits for a client. A timer wakes the wait every KBtPollMicros to check the radio:
// when Bluetooth is switched off the listening socket simply never completes, so
// without this the daemon would sit silent. Returns KErrNotReady in that case.
TInt CBtLink::Accept(RFs& aFs)
	{
	DropClient();
	TInt r = iConn.Open(iSockServ);
	if (r != KErrNone)
		return r;
	TRequestStatus st, ts;
	iListen.Accept(iConn, st);
	RTimer timer;
	if (timer.CreateLocal() != KErrNone)
		{
		// No timer: fall back to a plain blocking accept.
		User::WaitForRequest(st);
		if (st.Int() != KErrNone)
			{
			iConn.Close();
			return st.Int();
			}
		iConnOpen = ETrue;
		return KErrNone;
		}
	timer.After(ts, KBtPollMicros);
	for (;;)
		{
		User::WaitForRequest(st, ts);
		if (st.Int() != KRequestPending)
			break;				// a client, or an error, completed the accept
		// The timer fired first: is the radio still on?
		if (BtPowerState(aFs) == 0)
			{
			iListen.CancelAccept();
			User::WaitForRequest(st);
			timer.Close();
			iConn.Close();
			return KErrNotReady;
			}
		timer.After(ts, KBtPollMicros);
		}
	timer.Cancel();
	User::WaitForRequest(ts);
	timer.Close();
	if (st.Int() != KErrNone)
		{
		iConn.Close();
		return st.Int();
		}
	iConnOpen = ETrue;
	return KErrNone;
	}

void CBtLink::PeerName(TDes& aOut)
	{
	TBTSockAddr peer;
	iConn.RemoteName(peer);
	peer.BTAddr().GetReadable(aOut);
	}

void CBtLink::DropClient()
	{
	if (iConnOpen) { iConn.Close(); iConnOpen = EFalse; }
	}

TInt CBtLink::Read(TUint8* aBuf, TInt aMax)
	{
	if (!iConnOpen) return KErrDisconnected;
	TPtr8 p(aBuf, 0, aMax);
	TSockXfrLength len;
	TRequestStatus st;
	iConn.RecvOneOrMore(p, 0, st, len);
	User::WaitForRequest(st);
	return st.Int() == KErrNone ? p.Length() : st.Int();
	}

TInt CBtLink::Write(const TDesC8& aData)
	{
	if (!iConnOpen) return KErrDisconnected;
	TRequestStatus st;
	iConn.Write(aData, st);
	User::WaitForRequest(st);
	return st.Int();
	}

void CBtLink::Close()
	{
	if (iConnOpen) { iConn.Close(); iConnOpen = EFalse; }
	if (iListenOpen) { iListen.Close(); iListenOpen = EFalse; }
	if (iSockServOpen) { iSockServ.Close(); iSockServOpen = EFalse; }
	}

// ------------------------------------------------------------------------------------------------
// buffered channel: lines for JSON, exact byte counts for payloads

class CChannel
	{
public:
	CChannel();
	~CChannel();
	void SetLink(MLink* aLink);		// takes ownership
	MLink* Link() { return iLink; }
	void Reset();
	TInt ReadLine(TDes8& aLine);
	TInt ReadExact(TDes8& aBuf, TInt aLen);
	TInt Write(const TDesC8& aData);
private:
	TInt Fill();
	MLink* iLink;
	HBufC8* iBuf;
	TInt iStart, iEnd;
	};

CChannel::CChannel() : iLink(0), iBuf(0), iStart(0), iEnd(0) {}
CChannel::~CChannel()
	{
	delete iBuf;
	delete iLink;
	}

void CChannel::SetLink(MLink* aLink)
	{
	delete iLink;
	iLink = aLink;
	delete iBuf;
	// HBufC8::New leaves Length() at 0; give the descriptor its full size so Mid()/operator[]
	// over the buffered range are valid (the channel tracks its own iStart/iEnd).
	iBuf = HBufC8::New(16384);
	if (iBuf)
		iBuf->Des().SetLength(iBuf->Des().MaxLength());
	iStart = iEnd = 0;
	}

void CChannel::Reset() { iStart = iEnd = 0; }

TInt CChannel::Fill()
	{
	if (!iLink || !iBuf)
		return KErrNotReady;
	if (iStart > 0)
		{
		TUint8* p = const_cast<TUint8*>(iBuf->Ptr());
		TInt n = iEnd - iStart;
		if (n > 0)
			Mem::Move(p, p + iStart, n);
		iStart = 0;
		iEnd = n;
		}
	const TInt cap = iBuf->Des().MaxLength();
	if (iEnd >= cap)
		return KErrOverflow;
	TInt r = iLink->Read(const_cast<TUint8*>(iBuf->Ptr()) + iEnd, cap - iEnd);
	if (r < 0)
		return r;
	if (r == 0)
		return KErrEof;
	iEnd += r;
	return KErrNone;
	}

TInt CChannel::ReadLine(TDes8& aLine)
	{
	aLine.SetLength(0);
	for (;;)
		{
		const TUint8* buf = iBuf->Ptr();
		for (TInt i = iStart; i < iEnd; i++)
			{
			if (buf[i] == '\n')
				{
				TInt n = i - iStart;
				if (n > 0 && buf[i - 1] == '\r')
					n--;
				if (n > aLine.MaxLength())
					n = aLine.MaxLength();
				aLine.Copy(iBuf->Mid(iStart, n));
				iStart = i + 1;
				return aLine.Length();
				}
			}
		if (iEnd - iStart >= aLine.MaxLength())
			return KErrOverflow;
		TInt r = Fill();
		if (r != KErrNone)
			return r;
		}
	}

TInt CChannel::ReadExact(TDes8& aBuf, TInt aLen)
	{
	aBuf.SetLength(0);
	if (aLen > aBuf.MaxLength())
		return KErrOverflow;
	while (aBuf.Length() < aLen)
		{
		TInt avail = iEnd - iStart;
		if (avail > 0)
			{
			TInt n = aLen - aBuf.Length();
			if (n > avail)
				n = avail;
			aBuf.Append(iBuf->Mid(iStart, n));
			iStart += n;
			continue;
			}
		TInt r = Fill();
		if (r != KErrNone)
			return r;
		}
	return KErrNone;
	}

TInt CChannel::Write(const TDesC8& aData)
	{
	if (!iLink)
		return KErrNotReady;
	return iLink->Write(aData);
	}

// ------------------------------------------------------------------------------------------------
// request: a flat JSON object with string, integer and boolean values

class CRequest
	{
public:
	CRequest() : iId(0), iCount(0) {}
	TInt Parse(const TDesC8& aLine);
	TInt Id() const { return iId; }
	TBool Has(const char* aKey) const;
	TInt Int(const char* aKey, TInt aDef) const;
	TBool Bool(const char* aKey, TBool aDef) const;
	TInt Str(const char* aKey, TDes& aOut) const;		// UTF-8 in the line to UTF-16
	TInt Str8(const char* aKey, TDes8& aOut) const;	// raw bytes (hex fields)
private:
	struct TField
		{
		TBuf8<24> iKey;
		TBuf8<1024> iVal;
		TInt iNum;
		TBool iIsStr;
		};
	TField iField[KMaxFields];
	TInt iCount;
	TInt iId;
	TField* Find(const char* aKey) const;
	};

CRequest::TField* CRequest::Find(const char* aKey) const
	{
	TPtrC8 k((const TUint8*)aKey);
	for (TInt i = 0; i < iCount; i++)
		if (iField[i].iKey == k)
			return const_cast<TField*>(&iField[i]);
	return 0;
	}

static TInt Hex4(const TDesC8& aS, TInt aAt)
	{
	TInt v = 0;
	for (TInt i = 0; i < 4; i++)
		{
		TUint8 c = aS[aAt + i];
		TInt d;
		if (c >= '0' && c <= '9') d = c - '0';
		else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
		else return -1;
		v = v * 16 + d;
		}
	return v;
	}

static void SlashToBack(TDes& aPath)
	{
	for (TInt i = 0; i < aPath.Length(); i++)
		if (aPath[i] == '/')
			aPath[i] = '\\';
	}

static void AppendUtf8(TDes8& aOut, TUint aCp)
	{
	if (aCp < 0x80)
		aOut.Append((TUint8)aCp);
	else if (aCp < 0x800)
		{
		aOut.Append((TUint8)(0xC0 | (aCp >> 6)));
		aOut.Append((TUint8)(0x80 | (aCp & 0x3F)));
		}
	else if (aCp < 0x10000)
		{
		aOut.Append((TUint8)(0xE0 | (aCp >> 12)));
		aOut.Append((TUint8)(0x80 | ((aCp >> 6) & 0x3F)));
		aOut.Append((TUint8)(0x80 | (aCp & 0x3F)));
		}
	else
		{
		aOut.Append((TUint8)(0xF0 | (aCp >> 18)));
		aOut.Append((TUint8)(0x80 | ((aCp >> 12) & 0x3F)));
		aOut.Append((TUint8)(0x80 | ((aCp >> 6) & 0x3F)));
		aOut.Append((TUint8)(0x80 | (aCp & 0x3F)));
		}
	}

// Decode a string body starting after the opening quote; stops at the closing quote.
static TInt ParseJsonString(const TDesC8& aS, TInt& aPos, TDes8& aOut)
	{
	aOut.SetLength(0);
	while (aPos < aS.Length())
		{
		TUint8 c = aS[aPos++];
		if (c == '"')
			return KErrNone;
		if (c == '\\')
			{
			if (aPos >= aS.Length())
				return KErrArgument;
			TUint8 e = aS[aPos++];
			switch (e)
				{
			case '"': case '\\': case '/': aOut.Append(e); break;
			case 'b': aOut.Append(0x08); break;
			case 'f': aOut.Append(0x0c); break;
			case 'n': aOut.Append(0x0a); break;
			case 'r': aOut.Append(0x0d); break;
			case 't': aOut.Append(0x09); break;
			case 'u':
				{
				if (aPos + 4 > aS.Length())
					return KErrArgument;
				TInt v = Hex4(aS, aPos);
				if (v < 0)
					return KErrArgument;
				aPos += 4;
				AppendUtf8(aOut, (TUint)v);
				break;
				}
			default:
				return KErrArgument;
				}
			}
		else
			aOut.Append(c);
		}
	return KErrArgument;
	}

TInt CRequest::Parse(const TDesC8& aLine)
	{
	iCount = 0;
	iId = 0;
	TInt p = 0;
	const TInt n = aLine.Length();
	while (p < n && (aLine[p] == ' ' || aLine[p] == '\t')) p++;
	if (p >= n || aLine[p] != '{')
		return KErrArgument;
	p++;
	for (;;)
		{
		while (p < n && (aLine[p] == ' ' || aLine[p] == '\t' || aLine[p] == ',')) p++;
		if (p >= n)
			return KErrArgument;
		if (aLine[p] == '}')
			{
			p++;
			break;
			}
		if (aLine[p] != '"' || iCount >= KMaxFields)
			return KErrArgument;
		p++;
		TField& f = iField[iCount];
		f.iVal.SetLength(0);
		f.iNum = 0;
		f.iIsStr = EFalse;
		TInt keyEnd = p;
		while (keyEnd < n && aLine[keyEnd] != '"') keyEnd++;
		if (keyEnd >= n || keyEnd - p > 23)
			return KErrArgument;
		f.iKey.Copy(aLine.Mid(p, keyEnd - p));
		p = keyEnd + 1;
		while (p < n && (aLine[p] == ' ' || aLine[p] == '\t')) p++;
		if (p >= n || aLine[p] != ':')
			return KErrArgument;
		p++;
		while (p < n && (aLine[p] == ' ' || aLine[p] == '\t')) p++;
		if (p >= n)
			return KErrArgument;
		if (aLine[p] == '"')
			{
			p++;
			TInt r = ParseJsonString(aLine, p, f.iVal);
			if (r != KErrNone)
				return r;
			f.iIsStr = ETrue;
			}
		else if (aLine.Mid(p, 4) == _L8("true"))
			{ f.iNum = 1; p += 4; }
		else if (aLine.Mid(p, 5) == _L8("false"))
			{ f.iNum = 0; p += 5; }
		else if (aLine.Mid(p, 4) == _L8("null"))
			{ f.iNum = 0; p += 4; }
		else
			{
			TBool neg = EFalse;
			if (aLine[p] == '-') { neg = ETrue; p++; }
			TInt start = p;
			TInt v = 0;
			while (p < n && aLine[p] >= '0' && aLine[p] <= '9')
				{ v = v * 10 + (aLine[p] - '0'); p++; }
			if (p == start)
				return KErrArgument;
			f.iNum = neg ? -v : v;
			}
		iCount++;
		}
	while (p < n && (aLine[p] == ' ' || aLine[p] == '\t')) p++;
	if (p < n)
		return KErrArgument;
	TField* id = Find("id");
	if (id)
		iId = id->iNum;
	return KErrNone;
	}

TBool CRequest::Has(const char* aKey) const { return Find(aKey) != 0; }

TInt CRequest::Int(const char* aKey, TInt aDef) const
	{
	TField* f = Find(aKey);
	return f ? f->iNum : aDef;
	}

TBool CRequest::Bool(const char* aKey, TBool aDef) const
	{
	TField* f = Find(aKey);
	return f ? (f->iNum != 0) : aDef;
	}

TInt CRequest::Str(const char* aKey, TDes& aOut) const
	{
	TField* f = Find(aKey);
	if (!f)
		return KErrNotFound;
	if (!f->iIsStr)
		return KErrArgument;
	return Utf8ToUtf16(f->iVal, aOut);
	}

TInt CRequest::Str8(const char* aKey, TDes8& aOut) const
	{
	TField* f = Find(aKey);
	if (!f)
		return KErrNotFound;
	if (!f->iIsStr)
		return KErrArgument;
	aOut.Copy(f->iVal);
	return KErrNone;
	}

// ------------------------------------------------------------------------------------------------
// writer: one JSON reply line, streamed through a small buffer

class CWriter
	{
public:
	CWriter(CChannel& aCh) : iCh(aCh) { iBuf.Zero(); }
	void Begin(TInt aId);
	void Fail(TInt aId, TInt aCode, const char* aMsg);
	void KeyStr(const char* aKey, const TDesC& aVal);
	void KeyAscii(const char* aKey, const char* aVal);
	void KeyInt(const char* aKey, TInt aVal);
	void KeyUint(const char* aKey, TUint aVal);
	void KeyHex(const char* aKey, TUint aVal);
	void Raw(const char* aJson);
	void RawDes(const TDesC8& aData);
	void End();
private:
	void Chunk(const TDesC8& aData);
	void Flush();
	CChannel& iCh;
	TBuf8<1024> iBuf;
	};

void CWriter::Flush()
	{
	if (iBuf.Length())
		{
		iCh.Write(iBuf);
		iBuf.Zero();
		}
	}

void CWriter::Chunk(const TDesC8& aData)
	{
	if (aData.Length() <= iBuf.MaxLength() - iBuf.Length())
		{
		iBuf.Append(aData);
		return;
		}
	Flush();
	if (aData.Length() > iBuf.MaxLength())
		iCh.Write(aData);
	else
		iBuf.Append(aData);
	}

void CWriter::Begin(TInt aId)
	{
	TBuf8<32> b;
	b.Append(_L8("{\"id\":"));
	b.AppendNum(aId);
	b.Append(_L8(",\"ok\":true"));
	Chunk(b);
	}

void CWriter::Fail(TInt aId, TInt aCode, const char* aMsg)
	{
	TBuf8<256> b;
	b.Append(_L8("{\"id\":"));
	b.AppendNum(aId);
	b.Append(_L8(",\"ok\":false,\"error\":\""));
	b.Append(TPtrC8((const TUint8*)aMsg));
	b.Append(_L8("\",\"code\":"));
	b.AppendNum(aCode);
	b.Append(_L8("}\n"));
	Chunk(b);
	Flush();
	}

void CWriter::KeyStr(const char* aKey, const TDesC& aVal)
	{
	TBuf8<2048> b;
	b.Append(_L8(",\""));
	b.Append(TPtrC8((const TUint8*)aKey));
	b.Append(_L8("\":\""));
	JsonEscapeInto(aVal, b);
	b.Append('"');
	Chunk(b);
	}

void CWriter::KeyAscii(const char* aKey, const char* aVal)
	{
	TBuf8<256> b;
	b.Append(_L8(",\""));
	b.Append(TPtrC8((const TUint8*)aKey));
	b.Append(_L8("\":\""));
	b.Append(TPtrC8((const TUint8*)aVal));
	b.Append('"');
	Chunk(b);
	}

void CWriter::KeyInt(const char* aKey, TInt aVal)
	{
	TBuf8<40> b;
	b.Append(_L8(",\""));
	b.Append(TPtrC8((const TUint8*)aKey));
	b.Append(_L8("\":"));
	b.AppendNum(aVal);
	Chunk(b);
	}

void CWriter::KeyUint(const char* aKey, TUint aVal)
	{
	TBuf8<40> b;
	b.Append(_L8(",\""));
	b.Append(TPtrC8((const TUint8*)aKey));
	b.Append(_L8("\":"));
	b.AppendNum(aVal);
	Chunk(b);
	}

void CWriter::KeyHex(const char* aKey, TUint aVal)
	{
	TBuf8<40> b;
	b.Append(_L8(",\""));
	b.Append(TPtrC8((const TUint8*)aKey));
	b.Append(_L8("\":\"0x"));
	b.AppendNum(aVal, EHex);
	b.Append('"');
	Chunk(b);
	}

void CWriter::Raw(const char* aJson) { Chunk(TPtrC8((const TUint8*)aJson)); }
void CWriter::RawDes(const TDesC8& aData) { Chunk(aData); }

void CWriter::End()
	{
	Chunk(TPtrC8((const TUint8*)"}\n"));
	Flush();
	}

// ------------------------------------------------------------------------------------------------
// the server

class CServer
	{
public:
	CServer() : iLinkKind(0), iPort(5555), iBtChannel(22), iUnit(1), iSelfTest(0), iAuthed(EFalse), iAuthFails(0) {}
	TInt Run();
private:
	TInt LoadConfig();
	TInt EnsureToken();
	TBool ConfirmConnection(const TDesC& aPeer);
	void NewNonce();
	void CmdHello(const CRequest& aReq);
	void CmdAuth(const CRequest& aReq);
	void ResetSession();
	TInt ParseArgs(const TDesC& aCmdLine);
	TInt OpenTransport();
	TInt SelfTestTcp(TInt aPort);
	TInt TestStep(CChannel& aClient, const TDesC8& aReqLine, TDes8& aReply);
	void Serve();
	void ServeLines();
	void Log(const TDesC& aText);
	TInt OpenBtUntilReady(CBtLink* aLink);
	TInt WaitBtOn();
	TBool DoRequest(const CRequest& aReq);
	void SendError(const CRequest& aReq, TInt aCode, const char* aMsg);
	void CmdPing(const CRequest& aReq);
	void CmdInfo(const CRequest& aReq);
	void CmdLs(const CRequest& aReq);
	void CmdPull(const CRequest& aReq);
	void CmdPush(const CRequest& aReq);
	TInt CmdScreenshot(const CRequest& aReq);
	void CmdKey(const CRequest& aReq);
	TUint32 ReqCrc(const CRequest& aReq, TBool& aHas) const;
	TInt KeyCode(const TDesC8& aName) const;

	RFs iFs;
	CChannel iChannel;
	TInt iLinkKind;		// 0 tcp, 1 serial, 2 bt
	TInt iPort;
	TInt iBtChannel;
	TInt iUnit;
	TInt iSelfTest;		// tcp port for the loopback self test, 0 = off
	TBuf8<128> iTokenHex;
	TBuf8<32> iToken;		// raw token bytes
	TBuf8<16> iNonce;
	TBuf8<32> iNonceHex;
	TBool iAuthed;
	TInt iAuthFails;
	TBuf<160> iConfirmText;	// kept alive while the global query dialog is open
	TBuf<64> iAllowedPeer;	// peer approved for the rest of this sydbd session
	};

TInt CServer::LoadConfig()
	{
	RFile f;
	TInt r = f.Open(iFs, _L("C:\\data\\sydbd.ini"), EFileRead | EFileShareReadersOnly);
	if (r != KErrNone)
		return KErrNone;
	TBuf8<2048> data;
	f.Read(data);
	f.Close();
	TInt p = 0;
	while (p < data.Length())
		{
		TInt e = p;
		while (e < data.Length() && data[e] != '\n' && data[e] != '\r') e++;
		TPtrC8 line = data.Mid(p, e - p);
		p = e + 1;
		if (line.Length() == 0 || line[0] == '#')
			continue;
		TInt eq = line.Locate('=');
		if (eq <= 0)
			continue;
		TPtrC8 key = line.Left(eq);
		TPtrC8 val = line.Mid(eq + 1);
		TLex8 lx(val);
		TInt v = 0;
		if (key == _L8("transport"))
			{
			if (val.Left(3).CompareF(_L8("ser")) == 0) iLinkKind = 1;
			else if (val.Left(2).CompareF(_L8("bt")) == 0) iLinkKind = 2;
			else iLinkKind = 0;
			}
		else if (key == _L8("port") && lx.Val(v) == KErrNone)
			iPort = v;
		else if (key == _L8("bt_channel") && lx.Val(v) == KErrNone)
			iBtChannel = v;
		else if (key == _L8("serial") && lx.Val(v) == KErrNone)
			iUnit = v;
		else if (key == _L8("token"))
			iTokenHex.Copy(val);
		else if (key == _L8("selftest") && lx.Val(v) == KErrNone)
			iSelfTest = v;
		}
	return KErrNone;
	}

TInt CServer::EnsureToken()
	{
	if (iTokenHex.Length() == 0)
		{
		RFile f;
		TInt r = f.Open(iFs, _L("C:\\data\\sydbd.token"), EFileRead | EFileShareReadersOnly);
		if (r == KErrNone)
			{
			TBuf8<256> d;
			f.Read(d);
			f.Close();
			// trim whitespace
			while (d.Length() > 0 && (d[d.Length() - 1] == '\r' || d[d.Length() - 1] == '\n' || d[d.Length() - 1] == ' '))
				d.SetLength(d.Length() - 1);
			iTokenHex.Copy(d);
			}
		}
	TInt r = HexToBin(iTokenHex, iToken);
	if (r == KErrNone && iToken.Length() >= 16)
		{
		P("token: using configured hex value");
		return KErrNone;
		}
	if (iTokenHex.Length() >= 6)
		{
		iToken.Copy(iTokenHex);
		P("token: using configured short code");
		return KErrNone;
		}
	// First boot: generate an easy-to-type 6-digit pairing PIN in C:\data\sydbd.token.
	TBuf8<6> raw;
	RandomBytes(raw);
	iTokenHex.Zero();
	for (TInt i = 0; i < 6; i++)
		iTokenHex.Append((TUint8)('0' + (raw[i] % 10)));
	iToken.Copy(iTokenHex);
	RFile f;
	r = f.Replace(iFs, _L("C:\\data\\sydbd.token"), EFileWrite | EFileShareAny);
	if (r == KErrNone)
		{
		f.Write(iTokenHex);
		f.Close();
		}
	P("token: generated C:\\data\\sydbd.token -> %d", r);
	return r == KErrNone ? KErrNone : r;
	}

// Every link is authorised by the person holding the phone, before any byte of
// the protocol is answered. If the notifier cannot show the dialog, the
// connection is denied: there is no silent path into the device.
TBool CServer::ConfirmConnection(const TDesC& aPeer)
	{
	// Avkon's NewL leaves only when it cannot allocate the query object. The
	// GCCE runtime here has no C++ exception handling (and euser exports no
	// TTrap::Trap), so this call is deliberately not wrapped in a trap: a
	// failure must never turn into a silently authorised connection.
	CAknGlobalConfirmationQuery* query = CAknGlobalConfirmationQuery::NewL();
	if (!query)
		{
		P("confirm: cannot create query");
		return EFalse;
		}

	iConfirmText.Zero();
	iConfirmText.Append(_L("Allow sydb connection from "));
	const TInt room = iConfirmText.MaxLength() - iConfirmText.Length() - 1;
	if (room > 0)
		iConfirmText.Append(aPeer.Left(room));
	iConfirmText.Append('?');

	TRequestStatus status;
	query->ShowConfirmationQueryL(status, iConfirmText, KSoftkeysYesNo, 0,
			KNullDesC, 0, 0, CAknQueryDialog::ENoTone, EFalse);
	User::WaitForRequest(status);
	const TBool allowed = (status.Int() == KSoftkeyYes);
	P("confirm: %d -> %s", status.Int(), allowed ? "yes" : "no");
	delete query;
	return allowed;
	}

void CServer::NewNonce()
	{
	iNonce.SetLength(16);
	RandomBytes(iNonce);
	BinToHex(iNonce, iNonceHex);
	}

void CServer::ResetSession()
	{
	iAuthed = EFalse;
	NewNonce();
	}

void CServer::CmdHello(const CRequest& aReq)
	{
	ResetSession();
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.KeyAscii("ver", KVersion);
	w.KeyAscii("transport", iLinkKind == 1 ? "serial" : (iLinkKind == 2 ? "bt" : "tcp"));
	w.KeyAscii("auth", "required");
	TBuf8<40> nz;
	nz.Copy(iNonceHex);
	nz.Append('\0');
	w.KeyAscii("nonce", (const char*)nz.Ptr());
	w.End();
	}

void CServer::CmdAuth(const CRequest& aReq)
	{
	TBuf8<96> proof;
	TInt r = aReq.Str8("proof", proof);
	TUint8 mac[32];
	TBuf8<64> expected;
	if (r == KErrNone)
		{
		HmacSha256(iToken, iNonce, mac);
		TPtrC8 m(mac, 32);
		BinToHex(m, expected);
		}
	if (r == KErrNone && HexEqualCI(proof, expected))
		{
		iAuthed = ETrue;
		iAuthFails = 0;
		CWriter w(iChannel);
		w.Begin(aReq.Id());
		w.Raw(",\"auth\":\"ok\"");
		w.End();
		return;
		}
	iAllowedPeer.Zero();
	iAuthFails++;
	if (iAuthFails >= 5)
		{
		User::After(30000000);
		iAuthFails = 0;
		}
	SendError(aReq, KErrPermissionDenied, "bad token");
	}

TInt CServer::ParseArgs(const TDesC& aCmdLine)
	{
	TLex l(aCmdLine);
	TBuf<128> tok;
	for (;;)
		{
		l.SkipSpace();
		if (l.Eos())
			break;
		tok.Zero();
		if (l.Peek() == '"')
			{
			l.Inc();
			while (!l.Eos() && l.Peek() != '"')
				tok.Append(l.Get());
			if (!l.Eos()) l.Inc();
			}
		else
			{
			while (!l.Eos() && l.Peek() != ' ')
				tok.Append(l.Get());
			}
		if (tok.Left(6) == _L("--tcp"))
			{
			iLinkKind = 0;
			if (tok.Length() > 7 && tok[6] == '=')
				{
				TLex x(tok.Mid(7));
				TInt v;
				if (x.Val(v) == KErrNone) iPort = v;
				}
			}
		else if (tok.Left(4) == _L("--bt"))
			{
			iLinkKind = 2;
			if (tok.Length() > 5 && tok[4] == '=')
				{
				TLex x(tok.Mid(5));
				TInt v;
				if (x.Val(v) == KErrNone) iBtChannel = v;
				}
			}
		else if (tok.Left(8) == _L("--serial"))
			{
			iLinkKind = 1;
			if (tok.Length() > 9 && tok[8] == '=')
				{
				TLex x(tok.Mid(9));
				TInt v;
				if (x.Val(v) == KErrNone) iUnit = v;
				}
			}
		else if (tok.Left(10) == _L("--selftest"))
			{
			iSelfTest = 5599;
			if (tok.Length() > 11 && tok[10] == '=')
				{
				TLex x(tok.Mid(11));
				TInt v;
				if (x.Val(v) == KErrNone) iSelfTest = v;
				}
			}
		else if (tok.Left(7) == _L("--port="))
			{
			TLex x(tok.Mid(7));
			TInt v;
			if (x.Val(v) == KErrNone) iPort = v;
			}
		}
	return KErrNone;
	}

TInt CServer::OpenTransport()
	{
	if (iLinkKind == 1)
		{
		CSerialLink* s = new CSerialLink;
		if (!s)
			return KErrNoMemory;
		TInt r = KErrGeneral;
		for (TInt i = 0; i < 120; i++)	// started early, before the UART driver is ready
			{
			r = s->Open(iUnit);
			if (r == KErrNone)
				break;
			User::After(500000);
			}
		P("serial unit %d open -> %d", iUnit, r);
		if (r != KErrNone)
			{
			delete s;
			return r;
			}
		iChannel.SetLink(s);
		// The cable is one physical link, so it is authorised once when the
		// daemon starts. TCP authorises every accepted client separately.
		TBuf<64> serialPeer(_L("the serial cable"));
		if (!ConfirmConnection(serialPeer))
			{
			P("serial connection denied");
			iChannel.SetLink(0);
			return KErrAccessDenied;
			}
		// A greeting on the wire also tells qembian's serial chardev that the UART is alive;
		// the host skips replies whose id it did not ask for.
		TBuf8<96> hello;
		hello.Append(_L8("{\"event\":\"hello\",\"ver\":\""));
		hello.Append(TPtrC8((const TUint8*)KVersion));
		hello.Append(_L8("\",\"transport\":\"serial\",\"auth\":\"required\"}\n"));
		TInt hw = iChannel.Write(hello);
		P("hello write -> %d", hw);
		return KErrNone;
		}
	if (iLinkKind == 2)
		{
		CBtLink* b = new CBtLink;
		if (!b)
			return KErrNoMemory;
		// Bluetooth off at boot is normal (the daemon starts with the phone):
		// wait for it instead of exiting, and tell the user once.
		TInt r = OpenBtUntilReady(b);
		if (r != KErrNone)
			{
			P("bt open stopped -> %d", r);
			delete b;
			return r;
			}
		iChannel.SetLink(b);
		return KErrNone;
		}
	CTcpLink* t = new CTcpLink;
	if (!t)
		return KErrNoMemory;
	TInt r = t->Open(iPort);
	if (r != KErrNone)
		{
		P("tcp open -> %d", r);
		delete t;
		return r;
		}
	iChannel.SetLink(t);
	return KErrNone;
	}

static TBool ShowQuery(const TDesC& aMsg)
	{
	CAknGlobalConfirmationQuery* q = CAknGlobalConfirmationQuery::NewL();
	TRequestStatus st;
	q->ShowConfirmationQueryL(st, aMsg, KSoftkeysYesNo, 0, KNullDesC, 0, -1,
			CAknQueryDialog::ENoTone, ETrue);
	User::WaitForRequest(st);
	delete q;
	return st.Int() == KSoftkeyYes;
	}

static TUint32 FindWifiIp(TDes& aIpStr)
	{
	RSocketServ ss;
	TInetAddr bestAddr;
	TBool foundIp = EFalse;
	if (ss.Connect() == KErrNone)
		{
		RSocket sock;
		if (sock.Open(ss, KAfInet, KSockStream, KProtocolInetTcp) == KErrNone)
			{
			sock.SetOpt(KSoInetEnumInterfaces, KSolInetIfCtrl, 1);
			TPckgBuf<TSoInetInterfaceInfo> info;
			while (sock.GetOpt(KSoInetNextInterface, KSolInetIfCtrl, info) == KErrNone)
				{
				TInetAddr addr = info().iAddress;
				if (addr.IsV4Mapped())
					addr.ConvertToV4();
				TUint32 v4 = addr.Address();
				// Skip loopback (127.x.x.x) and link-local APIPA (169.254.x.x).
				if (addr.Family() == KAfInet && !addr.IsLoopback() && v4 != 0
						&& (v4 & 0xFFFF0000) != 0xA9FE0000)
					{
					bestAddr = addr;
					foundIp = ETrue;
					break;
					}
				}
			sock.Close();
			}
		ss.Close();
		}
	if (foundIp)
		{
		bestAddr.Output(aIpStr);
		return bestAddr.Address();
		}
	aIpStr.Copy(_L("No Wi-Fi IP"));
	return 0;
	}

static void ShowPairingInfo(TInt aPort, const TDesC8& aToken, TInt aProbeErr)
	{
	TBuf<32> ipStr;
	FindWifiIp(ipStr);

	TBuf<32> codeStr;
	TInt copyLen = aToken.Length() > 24 ? 24 : aToken.Length();
	for (TInt i = 0; i < copyLen; i++)
		codeStr.Append((TText)aToken[i]);

	TBuf<192> msg;
	if (aProbeErr == KErrNone)
		msg.Format(_L("sydb %S:%d\nCode: %S\nSelf-test: OK"), &ipStr, aPort, &codeStr);
	else
		msg.Format(_L("sydb %S:%d\nCode: %S\nSelf-test: FAIL %d"), &ipStr, aPort, &codeStr, aProbeErr);
	ShowQuery(msg);
	}

static TBool HasStopFlag(RFs& aFs)
	{
	TEntry e;
	return aFs.Entry(_L("C:\\data\\sydbd.stop"), e) == KErrNone;
	}

static void HandleMenuWhenRunning(RFs& aFs, TInt aLinkKind, TInt aPort, TInt aBtChannel, const TDesC8& aToken)
	{
	TBuf<32> codeStr;
	TInt copyLen = aToken.Length() > 24 ? 24 : aToken.Length();
	for (TInt i = 0; i < copyLen; i++)
		codeStr.Append((TText)aToken[i]);

	TBuf<192> msg;
	if (aLinkKind == 2)
		{
		msg.Format(_L("sydb BT ch %d\nCode: %S\nStop sydb?"), aBtChannel, &codeStr);
		}
	else
		{
		TBuf<32> ipStr;
		TUint32 ip = FindWifiIp(ipStr);
		if (ip == 0)
			{
			RSocketServ ss;
			RConnection conn;
			if (ss.Connect() == KErrNone)
				{
				if (conn.Open(ss) == KErrNone)
					{
					conn.Start();
					conn.Close();
					}
				ss.Close();
				}
			FindWifiIp(ipStr);
			}
		msg.Format(_L("sydb %S:%d\nCode: %S\nStop sydb?"), &ipStr, aPort, &codeStr);
		}
	if (ShowQuery(msg))
		{
		RProcess me;
		TProcessId myId = me.Id();
		TFindProcess find(_L("sydbd*"));
		TFullName name;
		while (find.Next(name) == KErrNone)
			{
			RProcess p;
			if (p.Open(find) == KErrNone)
				{
				if (p.Id() != myId)
					p.Kill(0);
				p.Close();
				}
			}
		aFs.Delete(_L("C:\\data\\sydbd.stop"));
		ShowQuery(_L("sydb stopped"));
		}
	}

// Appends one timestamped line to C:\data\sydbd.log. The file is the only record
// that survives a reboot; RDebug output needs a PC attached to the phone.
void CServer::Log(const TDesC& aText)
	{
	TDateTime dt;
	TTime now;
	now.HomeTime();
	dt = now.DateTime();
	TBuf<24> stamp;
	stamp.Format(_L("%02d:%02d:%02d "), dt.Hour(), dt.Minute(), dt.Second());
	RFile f;
	TInt r = f.Open(iFs, KLogPath, EFileWrite);
	if (r == KErrNotFound)
		r = f.Create(iFs, KLogPath, EFileWrite);
	if (r != KErrNone)
		return;
	TInt size = 0;
	f.Size(size);
	if (size > KLogMaxBytes)
		{
		f.SetSize(0);
		size = 0;
		}
	TInt pos = size;
	f.Seek(ESeekStart, pos);
	TBuf<320> text(stamp);
	text.Append(aText.Left(320 - stamp.Length() - 2));
	text.Append(_L("\r\n"));
	TBuf8<640> bytes;
	bytes.Copy(text);
	f.Write(bytes);
	f.Close();
	}

// Blocks while the Bluetooth radio is switched off. The user is told once; the wait
// ends when it is switched on (or its state cannot be read), or with KErrCancel
// when a stop was requested.
TInt CServer::WaitBtOn()
	{
	TBool warned = EFalse;
	while (BtPowerState(iFs) == 0)
		{
		if (!warned)
			{
			warned = ETrue;
			Log(_L("bt is off"));
			ShowQuery(_L("Bluetooth is off. Turn it on to use sydb."));
			}
		User::After(KBtPollMicros);
		if (HasStopFlag(iFs))
			return KErrCancel;
		}
	if (warned)
		{
		Log(_L("bt is on again"));
		User::After(1500000);		// let the stack finish powering up
		}
	return KErrNone;
	}

// Opens the RFCOMM listener, waiting while Bluetooth is off and retrying if the
// stack refuses. Returns KErrNone when it is open, or KErrCancel on a stop request.
TInt CServer::OpenBtUntilReady(CBtLink* aLink)
	{
	TBool warned = EFalse;
	for (;;)
		{
		if (WaitBtOn() != KErrNone)
			return KErrCancel;
		TInt r = aLink->Open(iBtChannel);
		if (r == KErrNone)
			{
			Log(_L("bt listening"));
			return KErrNone;
			}
		TBuf<64> msg;
		msg.Format(_L("bt open failed: %d"), r);
		Log(msg);
		if (!warned && BtPowerState(iFs) != 1)
			{
			// The radio state could not be read, so this is the only sign of trouble.
			warned = ETrue;
			ShowQuery(_L("Bluetooth is not available. Turn it on to use sydb."));
			}
		aLink->Close();
		User::After(KBtRetryMicros);
		if (HasStopFlag(iFs))
			return KErrCancel;
		}
	}

TInt CServer::Run()
	{
	TInt r = iFs.Connect();
	if (r != KErrNone)
		return r;
	LoadConfig();
	r = EnsureToken();
	if (r != KErrNone)
		{
		P("no token: %d", r);
		iFs.Close();
		return r;
		}
	ResetSession();
	TBuf<256> cmd;
	User::CommandLine(cmd);
	ParseArgs(cmd);
	if (iSelfTest)
		{
		r = SelfTestTcp(iSelfTest);
		P("selftest exit %d", r);
		iFs.Close();
		return r;
		}
	RMutex lock;
	if (lock.OpenGlobal(_L("sydbd_lock")) == KErrNone)
		{
		lock.Close();
		HandleMenuWhenRunning(iFs, iLinkKind, iPort, iBtChannel, iTokenHex);
		iFs.Close();
		return KErrNone;
		}
	lock.CreateGlobal(_L("sydbd_lock"));
	P("sydbd %s: transport %s", KVersion, iLinkKind == 1 ? "serial" : (iLinkKind == 2 ? "bt" : "tcp"));
	r = OpenTransport();
	if (r != KErrNone)
		{
		P("no transport: %d", r);
		TBuf<96> err;
		err.Format(_L("sydb open failed (%d)"), r);
		ShowQuery(err);
		lock.Close();
		iFs.Close();
		return r;
		}
	if (iLinkKind == 0)
		{
		TInt probe = ((CTcpLink*)iChannel.Link())->ProbeSelf(iPort);
		ShowPairingInfo(iPort, iTokenHex, probe);
		}
	else if (iLinkKind == 2)
		{
		TBuf<32> codeStr;
		TInt copyLen = iTokenHex.Length() > 24 ? 24 : iTokenHex.Length();
		for (TInt i = 0; i < copyLen; i++)
			codeStr.Append((TText)iTokenHex[i]);
		TBuf<160> msg;
		msg.Format(_L("sydb BT ch %d\nCode: %S\nReady!"), iBtChannel, &codeStr);
		ShowQuery(msg);
		}
	Serve();
	iChannel.SetLink(0);
	lock.Close();
	iFs.Close();
	return KErrNone;
	}

// Drives one request through the real socket path: the client sends, the server (same thread)
// reads and answers, the client reads the reply.
TInt CServer::TestStep(CChannel& aClient, const TDesC8& aReqLine, TDes8& aReply)
	{
	TInt r = aClient.Write(aReqLine);
	if (r != KErrNone)
		return r;
	HBufC8* lb = HBufC8::New(KMaxLine);
	if (!lb)
		return KErrNoMemory;
	TPtr8 line(const_cast<TUint8*>(lb->Ptr()), 0, KMaxLine);
	r = iChannel.ReadLine(line);
	if (r <= 0)
		{
		delete lb;
		return r < 0 ? r : KErrEof;
		}
	CRequest req;
	r = req.Parse(line);
	if (r == KErrNone && !DoRequest(req))
		r = KErrAbort;
	delete lb;
	if (r != KErrNone)
		return r;
	r = aClient.ReadLine(aReply);
	return r > 0 ? KErrNone : (r < 0 ? r : KErrEof);
	}

TInt CServer::SelfTestTcp(TInt aPort)
	{
	CTcpLink* srv = new CTcpLink;
	CTcpLink* cli = new CTcpLink;
	if (!srv || !cli)
		{
		delete srv;
		delete cli;
		return KErrNoMemory;
		}
	TInt r = srv->Open(aPort);
	if (r != KErrNone)
		{
		P("SELFTEST FAIL listen %d", r);
		delete srv;
		delete cli;
		return r;
		}
	iChannel.SetLink(srv);
	iChannel.Reset();
	ResetSession();
	r = cli->Connect(KInetAddrLoop, aPort);
	if (r == KErrNone)
		r = srv->Accept();
	if (r != KErrNone)
		{
		P("SELFTEST FAIL loopback connect/accept %d", r);
		delete cli;
		iChannel.SetLink(0);		// drops and deletes srv
		return r;
		}
	CChannel cc;
	cc.SetLink(cli);

	TBuf8<4096> reply;
	TInt fails = 0;

	// 1. hello hands out the nonce
	r = TestStep(cc, TPtrC8((const TUint8*)"{\"id\":1,\"op\":\"hello\"}\n"), reply);
	TBool ok = (r == KErrNone && Has(reply, "\"auth\":\"required\"") &&
	            Has(reply, "\"nonce\":\""));
	P("SELFTEST hello %s", ok ? "PASS" : "FAIL");
	if (!ok) fails++;

	// 2. auth with the right proof
	TUint8 mac[32];
	TBuf8<64> proofHex;
	HmacSha256(iToken, iNonce, mac);
	BinToHex(TPtrC8(mac, 32), proofHex);
	TBuf8<256> areq;
	areq.Append(_L8("{\"id\":2,\"op\":\"auth\",\"proof\":\""));
	areq.Append(proofHex);
	areq.Append(_L8("\"}\n"));
	r = TestStep(cc, areq, reply);
	ok = (r == KErrNone && iAuthed && Has(reply, "\"ok\":true"));
	P("SELFTEST auth %s", ok ? "PASS" : "FAIL");
	if (!ok) fails++;

	// 3. a real request over the accepted socket
	r = TestStep(cc, TPtrC8((const TUint8*)"{\"id\":3,\"op\":\"ping\"}\n"), reply);
	ok = (r == KErrNone && Has(reply, "\"pong\":true"));
	P("SELFTEST ping %s", ok ? "PASS" : "FAIL");
	if (!ok) fails++;

	// 4. and one that touches the file server
	r = TestStep(cc, TPtrC8((const TUint8*)"{\"id\":4,\"op\":\"ls\",\"path\":\"C:\\\\\"}\n"), reply);
	ok = (r == KErrNone && Has(reply, "\"items\":"));
	P("SELFTEST ls %s", ok ? "PASS" : "FAIL");
	if (!ok) fails++;

	// 5. a new session starts unauthenticated
	ResetSession();
	r = TestStep(cc, TPtrC8((const TUint8*)"{\"id\":5,\"op\":\"ping\"}\n"), reply);
	ok = (r == KErrNone && Has(reply, "\"ok\":false") && Has(reply, "-46"));
	P("SELFTEST gate %s", ok ? "PASS" : "FAIL");
	if (!ok) fails++;

	P("SELFTEST %s (%d failures)", fails ? "FAILED" : "PASSED", fails);
	cc.SetLink(0);			// drops and deletes cli
	iChannel.SetLink(0);		// drops and deletes srv
	return fails ? KErrGeneral : KErrNone;
	}

void CServer::Serve()
	{
	if (iLinkKind == 1)
		{
		ServeLines();
		return;
		}
	if (iLinkKind == 2)
		{
		CBtLink* b = (CBtLink*)iChannel.Link();
		for (;;)
			{
			TInt r = b->Accept(iFs);
			if (HasStopFlag(iFs))
				{
				iFs.Delete(_L("C:\\data\\sydbd.stop"));
				b->DropClient();
				ShowQuery(_L("sydb stopped"));
				return;
				}
			if (r != KErrNone)
				{
				// The listener is dead (Bluetooth switched off, or the stack
				// reset it). Close it and reopen it; the user hears about it only
				// if Bluetooth stays off.
				TBuf<64> msg;
				msg.Format(_L("bt accept failed: %d, reopening"), r);
				Log(msg);
				b->Close();
				User::After(1000000);	// never retry in a tight loop
				if (OpenBtUntilReady(b) != KErrNone)
					return;
				continue;
				}
			iChannel.Reset();
			ResetSession();
			TBuf<64> peerText;
			b->PeerName(peerText);
			if (peerText.Length() == 0)
				peerText = _L("Bluetooth client");
			{
			TBuf<96> msg(_L("bt client connected: "));
			msg.Append(peerText);
			Log(msg);
			}
			if (iAllowedPeer.Length() == 0 || iAllowedPeer != peerText)
				{
				if (!ConfirmConnection(peerText))
					{
					b->DropClient();
					P("bt client denied");
					Log(_L("bt client denied"));
					continue;
					}
				iAllowedPeer.Copy(peerText);
				}
			ServeLines();
			P("bt client gone");
			Log(_L("bt client gone"));
			}
		}
	CTcpLink* t = (CTcpLink*)iChannel.Link();
	for (;;)
		{
		TInt r = t->Accept();
		if (HasStopFlag(iFs))
			{
			iFs.Delete(_L("C:\\data\\sydbd.stop"));
			t->DropClient();
			ShowQuery(_L("sydb stopped"));
			return;
			}
		if (r != KErrNone)
			{
			P("accept -> %d, reopening RConnection", r);
			TBuf<96> errMsg;
			errMsg.Format(_L("sydb link lost (%d). Reconnecting Wi-Fi..."), r);
			ShowQuery(errMsg);
			t->Close();
			if (t->Open(iPort) != KErrNone)
				{
				ShowQuery(_L("sydb: Wi-Fi down"));
				User::After(3000000);
				}
			continue;
			}
		iChannel.Reset();
		ResetSession();
		TInetAddr peer;
		TBuf<64> peerText;
		if (t->PeerName(peer) == KErrNone)
			{
			TUint32 ip = peer.Address();
			peerText.Format(_L("%d.%d.%d.%d"), (TInt)((ip >> 24) & 0xff),
					(TInt)((ip >> 16) & 0xff), (TInt)((ip >> 8) & 0xff),
					(TInt)(ip & 0xff));
			}
		else
			peerText = _L("an unknown client");
		if (iAllowedPeer.Length() == 0 || iAllowedPeer != peerText)
			{
			if (!ConfirmConnection(peerText))
				{
				t->DropClient();
				P("client denied");
				continue;
				}
			iAllowedPeer.Copy(peerText);
			}
		ServeLines();
		P("client gone");
		}
	}

void CServer::ServeLines()
	{
	// both are big: the stack is small on purpose (no deep call trees here)
	HBufC8* lineBuf = HBufC8::New(KMaxLine);
	CRequest* req = new CRequest;
	if (!lineBuf || !req)
		{
		delete lineBuf;
		delete req;
		return;
		}
	TPtr8 line(const_cast<TUint8*>(lineBuf->Ptr()), 0, KMaxLine);
	for (;;)
		{
		TInt r = iChannel.ReadLine(line);
		if (r <= 0)
			{
			if (iLinkKind == 1)
				{
				// qembian's UART reports the end of a host connection as a read error: keep serving
				static TInt said;
				if (said++ < 3)
					P("serial read -> %d (waiting for the next client)", r);
				iChannel.Reset();
				User::After(200000);
				continue;
				}
			if (r < 0)
				P("link read -> %d", r);
			delete req;
			delete lineBuf;
			return;
			}
		if (req->Parse(line) != KErrNone)
			{
			P("bad request line");
			CWriter w(iChannel);
			w.Fail(0, KErrArgument, "bad request line");
			continue;
			}
		if (!DoRequest(*req))
			{
			delete req;
			delete lineBuf;
			return;
			}
		}
	}

TBool CServer::DoRequest(const CRequest& aReq)
	{
	TBuf<32> op;
	if (!aReq.Has("op") || aReq.Str("op", op) != KErrNone)
		{
		SendError(aReq, KErrArgument, "missing op");
		return ETrue;
		}
	if (op == _L("hello"))
		{
		CmdHello(aReq);
		return ETrue;
		}
	if (op == _L("auth"))
		{
		CmdAuth(aReq);
		return iAuthFails < 5;		// stop answering a client that keeps guessing
		}
	if (!iAuthed)
		{
		SendError(aReq, KErrPermissionDenied, "authentication required");
		return ETrue;
		}
	if (op == _L("ping")) CmdPing(aReq);
	else if (op == _L("info")) CmdInfo(aReq);
	else if (op == _L("ls")) CmdLs(aReq);
	else if (op == _L("pull")) CmdPull(aReq);
	else if (op == _L("push")) CmdPush(aReq);
	else if (op == _L("screenshot")) CmdScreenshot(aReq);
	else if (op == _L("key")) CmdKey(aReq);
	else SendError(aReq, KErrNotSupported, "unknown op");
	return ETrue;
	}

void CServer::SendError(const CRequest& aReq, TInt aCode, const char* aMsg)
	{
	CWriter w(iChannel);
	w.Fail(aReq.Id(), aCode, aMsg);
	}

void CServer::CmdPing(const CRequest& aReq)
	{
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.Raw(",\"pong\":true");
	w.KeyAscii("ver", KVersion);
	w.KeyUint("uptime_ms", (TUint)User::TickCount());
	w.End();
	}

void CServer::CmdInfo(const CRequest& aReq)
	{
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.KeyAscii("ver", KVersion);
	w.KeyAscii("transport", iLinkKind == 1 ? "serial" : (iLinkKind == 2 ? "bt" : "tcp"));
	w.KeyUint("uptime_ms", (TUint)User::TickCount());
	TInt v = 0;
	if (HAL::Get(HALData::EManufacturer, v) == KErrNone)
		w.KeyInt("manufacturer", v);
	if (HAL::Get(HALData::EModel, v) == KErrNone)
		w.KeyInt("model", v);
	if (HAL::Get(HALData::EManufacturerSoftwareBuild, v) == KErrNone)
		w.KeyInt("sw_version", v);
	RWsSession ws;
	if (ws.Connect() == KErrNone)
		{
		CWsScreenDevice* sd = new CWsScreenDevice(ws);
		if (sd && sd->Construct() == KErrNone)
			{
			TSize sz = sd->SizeInPixels();
			TBuf8<96> b;
			b.Append(_L8(",\"screen\":{\"w\":"));
			b.AppendNum(sz.iWidth);
			b.Append(_L8(",\"h\":"));
			b.AppendNum(sz.iHeight);
			b.Append(_L8(",\"mode\":"));
			b.AppendNum((TInt)sd->DisplayMode());
			b.Append('}');
			w.RawDes(b);
			}
		delete sd;
		ws.Close();
		}
	w.End();
	}

void CServer::CmdLs(const CRequest& aReq)
	{
	TFileName path;
	if (aReq.Str("path", path) != KErrNone)
		path = _L("C:\\");
	SlashToBack(path);
	if (path.Length() > 0 && path[path.Length() - 1] != '\\' && path.Locate('*') < 0 && path.Locate('?') < 0)
		path.Append('\\');		// GetDir("C:\\data") matches the entry, not its contents
	CDir* dir = 0;
	TInt r = iFs.GetDir(path, KEntryAttMaskSupported, ESortByName, dir);
	if (r != KErrNone)
		{
		SendError(aReq, r, "getdir failed");
		return;
		}
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.KeyStr("path", path);
	w.Raw(",\"items\":[");
	for (TInt i = 0; i < dir->Count(); i++)
		{
		const TEntry& e = (*dir)[i];
		if (i > 0)
			w.Raw(",");
		TBuf8<1800> nb;
		nb.Append(_L8("{\"name\":\""));
		JsonEscapeInto(e.iName, nb);
		if (e.iAtt & KEntryAttDir)
			nb.Append(_L8("\",\"type\":\"dir\""));
		else
			nb.Append(_L8("\",\"type\":\"file\""));
		nb.Append(_L8(",\"size\":"));
		nb.AppendNum(e.iSize);
		nb.Append(_L8(",\"mtime\":\""));
		TDateTime dt = e.iModified.DateTime();
		nb.AppendNum((dt.Year() / 1000) % 10);
		nb.AppendNum((dt.Year() / 100) % 10);
		nb.AppendNum((dt.Year() / 10) % 10);
		nb.AppendNum(dt.Year() % 10);
		nb.Append('-');
		if (dt.Month() < 10) nb.Append('0');
		nb.AppendNum(dt.Month());
		nb.Append('-');
		if (dt.Day() < 10) nb.Append('0');
		nb.AppendNum(dt.Day());
		nb.Append('T');
		if (dt.Hour() < 10) nb.Append('0');
		nb.AppendNum(dt.Hour());
		nb.Append(':');
		if (dt.Minute() < 10) nb.Append('0');
		nb.AppendNum(dt.Minute());
		nb.Append(':');
		if (dt.Second() < 10) nb.Append('0');
		nb.AppendNum(dt.Second());
		nb.Append(_L8("\",\"attrs\":"));
		nb.AppendNum((TInt)e.iAtt);
		nb.Append('}');
		w.RawDes(nb);
		}
	w.Raw("]");
	w.End();
	delete dir;
	}

TUint32 CServer::ReqCrc(const CRequest& aReq, TBool& aHas) const
	{
	aHas = EFalse;
	TBuf8<32> s;
	if (aReq.Str8("crc32", s) != KErrNone)
		return 0;
	aHas = ETrue;
	TLex8 lx(s);
	if (s.Length() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		lx = TLex8(s.Mid(2));
	TUint32 v = 0;
	if (lx.Val(v, s.Length() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') ? EHex : EDecimal) != KErrNone)
		return 0;
	return v;
	}

void CServer::CmdPull(const CRequest& aReq)
	{
	TFileName path;
	if (aReq.Str("path", path) != KErrNone)
		{
		SendError(aReq, KErrArgument, "missing path");
		return;
		}
	SlashToBack(path);
	RFile f;
	TInt r = f.Open(iFs, path, EFileRead | EFileShareReadersOnly);
	if (r != KErrNone)
		{
		SendError(aReq, r, "open failed");
		return;
		}
	TInt total = 0;
	f.Size(total);
	TInt off = aReq.Int("offset", 0);
	if (off < 0) off = 0;
	if (off > total) off = total;
	TInt len = total - off;
	TInt want = aReq.Int("len", -1);
	if (want >= 0 && want < len) len = want;
	if (len < 0) len = 0;
	TUint32 crc = 0;
	HBufC8* buf = HBufC8::New(KChunk);
	if (!buf)
		{
		f.Close();
		SendError(aReq, KErrNoMemory, "no memory");
		return;
		}
	f.Seek(ESeekStart, off);
	TInt left = len;
	while (left > 0)
		{
		TInt n = left < KChunk ? left : KChunk;
		TPtr8 d(buf->Des());
		d.SetLength(0);
		r = f.Read(d, n);
		if (r != KErrNone || buf->Length() == 0)
			break;
		crc = Crc(crc, buf->Ptr(), buf->Length());
		left -= buf->Length();
		}
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.Raw(",\"format\":\"raw\"");
	w.KeyInt("size", len);
	w.KeyInt("total", total);
	w.KeyHex("crc32", crc);
	w.End();
	f.Seek(ESeekStart, off);
	left = len;
	while (left > 0)
		{
		TInt n = left < KChunk ? left : KChunk;
		TPtr8 d(buf->Des());
		d.SetLength(0);
		r = f.Read(d, n);
		if (r != KErrNone || buf->Length() == 0)
			break;
		iChannel.Write(buf->Des());
		left -= buf->Length();
		}
	f.Close();
	delete buf;
	}

void CServer::CmdPush(const CRequest& aReq)
	{
	TFileName path;
	TInt size = aReq.Int("size", -1);
	if (aReq.Str("path", path) != KErrNone || size < 0)
		{
		SendError(aReq, KErrArgument, "push needs path and size");
		return;
		}
	SlashToBack(path);
	if (aReq.Bool("mkdir", EFalse))
		{
		TInt p = path.LocateReverse('\\');
		if (p > 0)
			iFs.MkDirAll(path.Left(p));
		}
	TFileName tmp(path);
	tmp.Append(_L(".sydb-tmp"));
	RFile f;
	TInt r = f.Replace(iFs, tmp, EFileWrite | EFileShareAny);
	if (r != KErrNone)
		{
		SendError(aReq, r, "cannot create temp file");
		return;
		}
	{
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.Raw(",\"go\":true");
	w.End();
	}
	HBufC8* buf = HBufC8::New(KChunk);
	if (!buf)
		{
		f.Close();
		iFs.Delete(tmp);
		return;
		}
	TUint32 crc = 0;
	TInt left = size;
	TBool failed = EFalse;
	while (left > 0)
		{
		TInt n = left < KChunk ? left : KChunk;
		TPtr8 d(buf->Des());
		d.SetLength(0);
		r = iChannel.ReadExact(d, n);
		if (r != KErrNone)
			{
			failed = ETrue;
			break;
			}
		crc = Crc(crc, buf->Ptr(), buf->Length());
		r = f.Write(buf->Des());
		if (r != KErrNone)
			{
			failed = ETrue;
			break;
			}
		left -= n;
		}
	f.Close();
	delete buf;
	if (failed)
		{
		iFs.Delete(tmp);
		return;	// the link is broken, nothing to reply on
		}
	TBool hasCrc;
	TUint32 want = ReqCrc(aReq, hasCrc);
	if (hasCrc && want != crc)
		{
		iFs.Delete(tmp);
		SendError(aReq, KErrCorrupt, "crc mismatch");
		return;
		}
	r = iFs.Replace(tmp, path);
	if (r != KErrNone)
		{
		iFs.Delete(tmp);
		SendError(aReq, r, "replace failed");
		return;
		}
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.KeyInt("size", size);
	w.KeyHex("crc32", crc);
	w.End();
	}

TInt CServer::CmdScreenshot(const CRequest& aReq)
	{
	RWsSession ws;
	TInt r = ws.Connect();
	if (r != KErrNone)
		{
		SendError(aReq, r, "window server not available");
		return KErrNone;
		}
	CWsScreenDevice* sd = new CWsScreenDevice(ws);
	if (!sd)
		{
		ws.Close();
		SendError(aReq, KErrNoMemory, "no memory");
		return KErrNone;
		}
	r = sd->Construct();
	if (r != KErrNone)
		{
		delete sd;
		ws.Close();
		SendError(aReq, r, "screen device failed");
		return KErrNone;
		}
	TSize sz = sd->SizeInPixels();
	CFbsBitmap* bmp = new CFbsBitmap();
	if (!bmp)
		{
		delete sd;
		ws.Close();
		SendError(aReq, KErrNoMemory, "no memory");
		return KErrNone;
		}
	r = bmp->Create(sz, sd->DisplayMode());
	if (r == KErrNone)
		r = sd->CopyScreenToBitmap(bmp);
	if (r != KErrNone)
		{
		delete bmp;
		delete sd;
		ws.Close();
		SendError(aReq, r, "screen capture failed");
		return KErrNone;
		}
	TInt w = sz.iWidth;
	TInt h = sz.iHeight;
	const TInt imgSize = w * 4 * h;

	CWriter out(iChannel);
	out.Begin(aReq.Id());
	out.Raw(",\"format\":\"bmp\"");
	out.KeyInt("w", w);
	out.KeyInt("h", h);
	out.KeyInt("size", 54 + imgSize);
	out.End();

	TBuf8<64> hdr;
	hdr.Append('B'); hdr.Append('M');
	const TUint32 fileSize = 54u + (TUint32)imgSize;
	hdr.Append((TUint8)fileSize); hdr.Append((TUint8)(fileSize >> 8));
	hdr.Append((TUint8)(fileSize >> 16)); hdr.Append((TUint8)(fileSize >> 24));
	for (TInt i = 0; i < 4; i++) hdr.Append(0);
	hdr.Append((TUint8)54); hdr.Append((TUint8)0); hdr.Append((TUint8)0); hdr.Append((TUint8)0);
	const TUint32 dib = 40;
	hdr.Append((TUint8)dib); hdr.Append(0); hdr.Append(0); hdr.Append(0);
	hdr.Append((TUint8)w); hdr.Append((TUint8)(w >> 8)); hdr.Append((TUint8)(w >> 16)); hdr.Append((TUint8)(w >> 24));
	hdr.Append((TUint8)h); hdr.Append((TUint8)(h >> 8)); hdr.Append((TUint8)(h >> 16)); hdr.Append((TUint8)(h >> 24));
	hdr.Append(1); hdr.Append(0);
	hdr.Append(32); hdr.Append(0);
	hdr.Append(0); hdr.Append(0); hdr.Append(0); hdr.Append(0);
	const TUint32 raw = (TUint32)imgSize;
	hdr.Append((TUint8)raw); hdr.Append((TUint8)(raw >> 8)); hdr.Append((TUint8)(raw >> 16)); hdr.Append((TUint8)(raw >> 24));
	const TUint32 ppm = 2835;
	for (TInt i = 0; i < 2; i++)
		{
		hdr.Append((TUint8)ppm); hdr.Append((TUint8)(ppm >> 8)); hdr.Append((TUint8)(ppm >> 16)); hdr.Append((TUint8)(ppm >> 24));
		}
	for (TInt i = 0; i < 2; i++)
		{
		hdr.Append(0); hdr.Append(0); hdr.Append(0); hdr.Append(0);
		}
	iChannel.Write(hdr);

	HBufC8* row = HBufC8::New(w * 4);
	if (!row)
		{
		delete bmp;
		delete sd;
		ws.Close();
		return KErrNoMemory;
		}
	for (TInt y = h - 1; y >= 0; y--)
		{
		row->Des().SetLength(w * 4);
		TPtr8 p(row->Des());
		bmp->GetScanLine(p, TPoint(0, y), w, EColor16MU);
		iChannel.Write(row->Des());
		}
	delete row;
	delete bmp;
	delete sd;
	ws.Close();
	return KErrNone;
	}

TInt CServer::KeyCode(const TDesC8& aName) const
	{
	if (aName == _L8("up")) return EKeyUpArrow;
	if (aName == _L8("down")) return EKeyDownArrow;
	if (aName == _L8("left")) return EKeyLeftArrow;
	if (aName == _L8("right")) return EKeyRightArrow;
	if (aName == _L8("ok") || aName == _L8("select")) return EKeyDevice3;	// EKeyOK
	if (aName == _L8("enter")) return EKeyEnter;
	if (aName == _L8("back") || aName == _L8("backspace")) return EKeyBackspace;
	if (aName == _L8("menu")) return EKeyMenu;
	if (aName == _L8("lsk")) return EKeyDevice1;
	if (aName == _L8("rsk")) return EKeyDevice2;
	if (aName == _L8("call") || aName == _L8("yes")) return EKeyYes;
	if (aName == _L8("end") || aName == _L8("no")) return EKeyNo;
	if (aName == _L8("power")) return EKeyOff;
	if (aName == _L8("volup")) return EKeyIncVolume;
	if (aName == _L8("voldown")) return EKeyDecVolume;
	if (aName.Length() == 1)
		return aName[0];
	return 0;
	}

void CServer::CmdKey(const CRequest& aReq)
	{
	TFileName keys;
	if (aReq.Str("keys", keys) != KErrNone)
		{
		SendError(aReq, KErrArgument, "missing keys");
		return;
		}
	RWsSession ws;
	TInt r = ws.Connect();
	if (r != KErrNone)
		{
		SendError(aReq, r, "window server not available");
		return;
		}
	TInt delay = aReq.Int("delay_ms", 30);
	if (delay < 0) delay = 0;
	TInt sent = 0;
	TLex l(keys);
	while (!l.Eos())
		{
		TBuf<32> name;
		while (!l.Eos() && l.Peek() != ',')
			name.Append(l.Get());
		if (!l.Eos()) l.Inc();
		if (name.Length() == 0)
			continue;
		TBuf8<32> n8;
		n8.Copy(name);
		TInt code = KeyCode(n8);
		if (code == 0)
			continue;
		TKeyEvent ev;
		ev.iCode = code;
		ev.iScanCode = 0;
		ev.iModifiers = 0;
		ev.iRepeats = 0;
		ws.SimulateKeyEvent(ev);
		ws.Flush();
		User::After(delay * 1000);
		sent++;
		}
	ws.Close();
	CWriter w(iChannel);
	w.Begin(aReq.Id());
	w.KeyInt("sent", sent);
	w.End();
	}

// ------------------------------------------------------------------------------------------------

GLDEF_C TInt E32Main()
	{
	P("start %s", KVersion);
	CrcInit();
	CTrapCleanup* cleanup = CTrapCleanup::New();
	TAny* mark = User::MarkCleanupStack();
	CServer* s = new CServer;
	TInt r = s ? s->Run() : KErrNoMemory;
	P("exit %d", r);
	User::UnMarkCleanupStack((TTrapHandler*)mark);
	delete s;
	delete cleanup;
	return r;
	}

// Startup glue called from startup.s (same entry protocol as qembian's devagent).
struct SDaThreadCreateInfo
	{
	TAny* iHandle;
	TInt iType;
	TThreadFunction iFunction;
	TAny* iPtr;
	};
struct SStdEpocThreadCreateInfo;
IMPORT_C TInt DaSetupThreadHeap(TBool, SStdEpocThreadCreateInfo&) asm("_ZN8UserHeap15SetupThreadHeapEiR24SStdEpocThreadCreateInfo");

IMPORT_C void DaExceptionsGlobals(TAny* aThis) asm("_ZN23TCppRTExceptionsGlobalsC1Ev");

extern "C" void DaRunThread(TBool aNotFirst, SDaThreadCreateInfo& aInfo)
	{
	TUint64 exceptionGlobals[64];
	TInt r = DaSetupThreadHeap(aNotFirst, (SStdEpocThreadCreateInfo&)aInfo);
	if (r == KErrNone)
		{
		DaExceptionsGlobals(exceptionGlobals);
		if (aNotFirst)
			r = (*aInfo.iFunction)(aInfo.iPtr);
		else
			{
			User::InitProcess();
			r = E32Main();
			}
		}
	User::Exit(r);
	}

extern "C" void DaInvariant() { User::Invariant(); }
extern "C" void DaHandleException(TAny* aInfo) { User::HandleException(aInfo); }
