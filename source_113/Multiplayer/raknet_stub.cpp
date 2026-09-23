#include "RakNetworkFactory.h"
#include "RakPeerInterface.h"
#include "RakNetTypes.h"
#include "FileListTransfer.h"
#include "FileList.h"
#include "IncrementalReadInterface.h"
#include "PluginInterface.h"
#include <cstdlib>
#include <cstring>

// ---------------------------------------------------------------------------
// Memory Allocation Function Pointers
// ---------------------------------------------------------------------------
void (*rakFree)(void *p) = free;
void* (*rakMalloc)(size_t size) = malloc;
void* (*rakRealloc)(void *p, size_t size) = realloc;

// ---------------------------------------------------------------------------
// PluginInterface Stubs
// ---------------------------------------------------------------------------
PluginInterface::PluginInterface() {}
PluginInterface::~PluginInterface() {}
void PluginInterface::OnAttach(RakPeerInterface *peer) { (void)peer; }
void PluginInterface::OnDetach(RakPeerInterface *peer) { (void)peer; }
void PluginInterface::OnStartup(RakPeerInterface *peer) { (void)peer; }
void PluginInterface::Update(RakPeerInterface *peer) { (void)peer; }
PluginReceiveResult PluginInterface::OnReceive(RakPeerInterface *peer, Packet *packet) { (void)peer; (void)packet; return RR_CONTINUE_PROCESSING; }
void PluginInterface::OnShutdown(RakPeerInterface *peer) { (void)peer; }
void PluginInterface::OnCloseConnection(RakPeerInterface *peer, SystemAddress systemAddress) { (void)peer; (void)systemAddress; }
void PluginInterface::OnDirectSocketSend(const char *data, const BitSize_t bitsUsed, SystemAddress remoteSystemAddress) { (void)data; (void)bitsUsed; (void)remoteSystemAddress; }
void PluginInterface::OnDirectSocketReceive(const char *data, const BitSize_t bitsUsed, SystemAddress remoteSystemAddress) { (void)data; (void)bitsUsed; (void)remoteSystemAddress; }
void PluginInterface::OnInternalPacket(InternalPacket *internalPacket, unsigned frameNumber, SystemAddress remoteSystemAddress, RakNetTime time, bool isSend) { (void)internalPacket; (void)frameNumber; (void)remoteSystemAddress; (void)time; (void)isSend; }

// ---------------------------------------------------------------------------
// SocketDescriptor Stubs
// ---------------------------------------------------------------------------
SocketDescriptor::SocketDescriptor()
{
	port = 0;
	hostAddress[0] = 0;
	isPS3LobbySocket = false;
}

SocketDescriptor::SocketDescriptor(unsigned short _port, const char *_hostAddress, bool _isPS3LobbySocket)
{
	port = _port;
	isPS3LobbySocket = _isPS3LobbySocket;
	if (_hostAddress)
	{
		strncpy_s(hostAddress, sizeof(hostAddress), _hostAddress, sizeof(hostAddress) - 1);
		hostAddress[sizeof(hostAddress) - 1] = 0;
	}
	else
	{
		hostAddress[0] = 0;
	}
}

// ---------------------------------------------------------------------------
// IncrementalReadInterface Stub
// ---------------------------------------------------------------------------
unsigned int IncrementalReadInterface::GetFilePart(char *filename, unsigned int startReadBytes, unsigned int numBytesToRead, void *preallocatedDestination, FileListNodeContext context)
{
	(void)filename; (void)startReadBytes; (void)numBytesToRead; (void)preallocatedDestination; (void)context;
	return 0;
}

// ---------------------------------------------------------------------------
// FileListTransfer Stubs
// ---------------------------------------------------------------------------
FileListTransfer::FileListTransfer() {}
FileListTransfer::~FileListTransfer() {}

unsigned short FileListTransfer::SetupReceive(FileListTransferCBInterface *handler, bool deleteHandler, SystemAddress allowedSender)
{
	(void)handler; (void)deleteHandler; (void)allowedSender;
	return 65535;
}

void FileListTransfer::Send(FileList *fileList, RakPeerInterface *rakPeer, SystemAddress recipient, unsigned short setID, PacketPriority priority, char orderingChannel, bool compressData, IncrementalReadInterface *_incrementalReadInterface, unsigned int _chunkSize)
{
	(void)fileList; (void)rakPeer; (void)recipient; (void)setID; (void)priority; (void)orderingChannel; (void)compressData; (void)_incrementalReadInterface; (void)_chunkSize;
}

void FileListTransfer::CancelReceive(unsigned short setId) { (void)setId; }
void FileListTransfer::RemoveReceiver(SystemAddress systemAddress) { (void)systemAddress; }
bool FileListTransfer::IsHandlerActive(unsigned short setId) { (void)setId; return false; }
void FileListTransfer::SetCallback(FileListProgress *cb) { (void)cb; }
PluginReceiveResult FileListTransfer::OnReceive(RakPeerInterface *peer, Packet *packet) { (void)peer; (void)packet; return RR_CONTINUE_PROCESSING; }
void FileListTransfer::OnShutdown(RakPeerInterface *peer) { (void)peer; }
void FileListTransfer::OnCloseConnection(RakPeerInterface *peer, SystemAddress systemAddress) { (void)peer; (void)systemAddress; }
void FileListTransfer::OnAttach(RakPeerInterface *peer) { (void)peer; }
void FileListTransfer::Update(RakPeerInterface *peer) { (void)peer; }

// ---------------------------------------------------------------------------
// FileList Stubs
// ---------------------------------------------------------------------------
FileList::FileList() {}
FileList::~FileList() {}

void FileList::AddFilesFromDirectory(const char *applicationDirectory, const char *subDirectory, bool writeHash, bool writeData, bool recursive, FileListNodeContext context)
{
	(void)applicationDirectory; (void)subDirectory; (void)writeHash; (void)writeData; (void)recursive; (void)context;
}

void FileList::Clear(void) {}
void FileList::Serialize(RakNet::BitStream *outBitStream) { (void)outBitStream; }
bool FileList::Deserialize(RakNet::BitStream *inBitStream) { (void)inBitStream; return false; }

void FileList::AddFile(const char *filename, const char *fullPathToFile, unsigned int fileLength, unsigned int dataLength, FileListNodeContext context, bool isAReference)
{
	(void)filename; (void)fullPathToFile; (void)fileLength; (void)dataLength; (void)context; (void)isAReference;
}

// ---------------------------------------------------------------------------
// RakPeerStub Implementation
// ---------------------------------------------------------------------------
class RakPeerStub : public RakPeerInterface
{
public:
	virtual ~RakPeerStub() {}

	virtual bool Startup( unsigned short maxConnections, int _threadSleepTimer, SocketDescriptor *socketDescriptors, unsigned socketDescriptorCount ) { (void)maxConnections; (void)_threadSleepTimer; (void)socketDescriptors; (void)socketDescriptorCount; return false; }
	virtual void InitializeSecurity(const char *pubKeyE, const char *pubKeyN, const char *privKeyP, const char *privKeyQ ) { (void)pubKeyE; (void)pubKeyN; (void)privKeyP; (void)privKeyQ; }
	virtual void DisableSecurity( void ) {}
	virtual void AddToSecurityExceptionList(const char *ip) { (void)ip; }
	virtual void RemoveFromSecurityExceptionList(const char *ip) { (void)ip; }
	virtual bool IsInSecurityExceptionList(const char *ip) { (void)ip; return false; }
	virtual void SetMaximumIncomingConnections( unsigned short numberAllowed ) { (void)numberAllowed; }
	virtual unsigned short GetMaximumIncomingConnections( void ) const { return 0; }
	virtual unsigned short NumberOfConnections(void) const { return 0; }
	virtual void SetIncomingPassword( const char* passwordData, int passwordDataLength ) { (void)passwordData; (void)passwordDataLength; }
	virtual void GetIncomingPassword( char* passwordData, int *passwordDataLength  ) { (void)passwordData; if (passwordDataLength) *passwordDataLength = 0; }
	virtual bool Connect( const char* host, unsigned short remotePort, const char *passwordData, int passwordDataLength, unsigned connectionSocketIndex=0 ) { (void)host; (void)remotePort; (void)passwordData; (void)passwordDataLength; (void)connectionSocketIndex; return false; }
	virtual void Shutdown( unsigned int blockDuration, unsigned char orderingChannel=0 ) { (void)blockDuration; (void)orderingChannel; }
	virtual bool IsActive( void ) const { return false; }
	virtual bool GetConnectionList( SystemAddress *remoteSystems, unsigned short *numberOfSystems ) const { (void)remoteSystems; if (numberOfSystems) *numberOfSystems = 0; return false; }
	virtual bool Send( const char *data, const int length, PacketPriority priority, PacketReliability reliability, char orderingChannel, SystemAddress systemAddress, bool broadcast ) { (void)data; (void)length; (void)priority; (void)reliability; (void)orderingChannel; (void)systemAddress; (void)broadcast; return false; }
	virtual void SendLoopback( const char *data, const int length ) { (void)data; (void)length; }
	virtual bool Send( const RakNet::BitStream * bitStream, PacketPriority priority, PacketReliability reliability, char orderingChannel, SystemAddress systemAddress, bool broadcast ) { (void)bitStream; (void)priority; (void)reliability; (void)orderingChannel; (void)systemAddress; (void)broadcast; return false; }
	virtual bool SendList( char **data, const int *lengths, const int numParameters, PacketPriority priority, PacketReliability reliability, char orderingChannel, SystemAddress systemAddress, bool broadcast ) { (void)data; (void)lengths; (void)numParameters; (void)priority; (void)reliability; (void)orderingChannel; (void)systemAddress; (void)broadcast; return false; }
	virtual Packet* Receive( void ) { return nullptr; }
	virtual void DeallocatePacket( Packet *packet ) { (void)packet; }
	virtual unsigned short GetMaximumNumberOfPeers( void ) const { return 0; }
	virtual void RegisterAsRemoteProcedureCall( const char* uniqueID, void ( *functionPointer ) ( RPCParameters *rpcParms ) ) { (void)uniqueID; (void)functionPointer; }
	virtual void RegisterClassMemberRPC( const char* uniqueID, void *functionPointer ) { (void)uniqueID; (void)functionPointer; }
	virtual void UnregisterAsRemoteProcedureCall( const char* uniqueID ) { (void)uniqueID; }
	virtual void SetNetworkIDManager( NetworkIDManager *manager ) { (void)manager; }
	virtual NetworkIDManager *GetNetworkIDManager(void) const { return nullptr; }
	virtual bool RPC( const char* uniqueID, const char *data, BitSize_t bitLength, PacketPriority priority, PacketReliability reliability, char orderingChannel, SystemAddress systemAddress, bool broadcast, RakNetTime *includedTimestamp, NetworkID networkID, RakNet::BitStream *replyFromTarget ) { (void)uniqueID; (void)data; (void)bitLength; (void)priority; (void)reliability; (void)orderingChannel; (void)systemAddress; (void)broadcast; (void)includedTimestamp; (void)networkID; (void)replyFromTarget; return false; }
	virtual bool RPC( const char* uniqueID, const RakNet::BitStream *bitStream, PacketPriority priority, PacketReliability reliability, char orderingChannel, SystemAddress systemAddress, bool broadcast, RakNetTime *includedTimestamp, NetworkID networkID, RakNet::BitStream *replyFromTarget ) { (void)uniqueID; (void)bitStream; (void)priority; (void)reliability; (void)orderingChannel; (void)systemAddress; (void)broadcast; (void)includedTimestamp; (void)networkID; (void)replyFromTarget; return false; }
	virtual void CloseConnection( const SystemAddress target, bool sendDisconnectionNotification, unsigned char orderingChannel=0 ) { (void)target; (void)sendDisconnectionNotification; (void)orderingChannel; }
	virtual void CancelConnectionAttempt( const SystemAddress target ) { (void)target; }
	virtual bool IsConnected(const SystemAddress systemAddress, bool includeInProgress=false, bool includeDisconnecting=false) { (void)systemAddress; (void)includeInProgress; (void)includeDisconnecting; return false; }
	virtual int GetIndexFromSystemAddress( const SystemAddress systemAddress ) { (void)systemAddress; return -1; }
	virtual SystemAddress GetSystemAddressFromIndex( int index ) { (void)index; return UNASSIGNED_SYSTEM_ADDRESS; }
	virtual void AddToBanList( const char *IP, RakNetTime milliseconds=0 ) { (void)IP; (void)milliseconds; }
	virtual void RemoveFromBanList( const char *IP ) { (void)IP; }
	virtual void ClearBanList( void ) {}
	virtual bool IsBanned( const char *IP ) { (void)IP; return false; }
	virtual void Ping( const SystemAddress target ) { (void)target; }
	virtual bool Ping( const char* host, unsigned short remotePort, bool onlyReplyOnAcceptingConnections, unsigned connectionSocketIndex=0 ) { (void)host; (void)remotePort; (void)onlyReplyOnAcceptingConnections; (void)connectionSocketIndex; return false; }
	virtual int GetAveragePing( const SystemAddress systemAddress ) { (void)systemAddress; return -1; }
	virtual int GetLastPing( const SystemAddress systemAddress ) const { (void)systemAddress; return -1; }
	virtual int GetLowestPing( const SystemAddress systemAddress ) const { (void)systemAddress; return -1; }
	virtual void SetOccasionalPing( bool doPing ) { (void)doPing; }
	virtual void SetOfflinePingResponse( const char *data, const unsigned int length ) { (void)data; (void)length; }
	virtual void GetOfflinePingResponse( char **data, unsigned int *length ) { if (data) *data = nullptr; if (length) *length = 0; }
	virtual SystemAddress GetInternalID( const SystemAddress systemAddress=UNASSIGNED_SYSTEM_ADDRESS, const int index=0 ) const { (void)systemAddress; (void)index; return UNASSIGNED_SYSTEM_ADDRESS; }
	virtual SystemAddress GetExternalID( const SystemAddress target ) const { (void)target; return UNASSIGNED_SYSTEM_ADDRESS; }
	virtual RakNetGUID GetGuidFromSystemAddress( const SystemAddress input ) const { (void)input; return RakNetGUID(); }
	virtual SystemAddress GetSystemAddressFromGuid( const RakNetGUID input ) const { (void)input; return UNASSIGNED_SYSTEM_ADDRESS; }
	virtual void SetTimeoutTime( RakNetTime timeMS, const SystemAddress target ) { (void)timeMS; (void)target; }
	virtual bool SetMTUSize( int size, const SystemAddress target=UNASSIGNED_SYSTEM_ADDRESS ) { (void)size; (void)target; return false; }
	virtual int GetMTUSize( const SystemAddress target ) const { (void)target; return 0; }
	virtual unsigned GetNumberOfAddresses( void ) { return 0; }
	virtual const char* GetLocalIP( unsigned int index ) { (void)index; return "127.0.0.1"; }
	virtual bool IsLocalIP( const char *ip ) { (void)ip; return false; }
	virtual void AllowConnectionResponseIPMigration( bool allow ) { (void)allow; }
	virtual bool AdvertiseSystem( const char *host, unsigned short remotePort, const char *data, int dataLength, unsigned connectionSocketIndex=0 ) { (void)host; (void)remotePort; (void)data; (void)dataLength; (void)connectionSocketIndex; return false; }
	virtual void SetSplitMessageProgressInterval(int interval) { (void)interval; }
	virtual int GetSplitMessageProgressInterval(void) const { return 0; }
	virtual void SetUnreliableTimeout(RakNetTime timeoutMS) { (void)timeoutMS; }
	virtual void SendTTL( const char* host, unsigned short remotePort, int ttl, unsigned connectionSocketIndex=0 ) { (void)host; (void)remotePort; (void)ttl; (void)connectionSocketIndex; }
	virtual void SetCompileFrequencyTable( bool doCompile ) { (void)doCompile; }
	virtual bool GetOutgoingFrequencyTable( unsigned int outputFrequencyTable[ 256 ] ) { (void)outputFrequencyTable; return false; }
	virtual bool GenerateCompressionLayer( unsigned int inputFrequencyTable[ 256 ], bool inputLayer ) { (void)inputFrequencyTable; (void)inputLayer; return false; }
	virtual bool DeleteCompressionLayer( bool inputLayer ) { (void)inputLayer; return false; }
	virtual float GetCompressionRatio( void ) const { return 0.0f; }
	virtual float GetDecompressionRatio( void ) const { return 0.0f; }
	virtual void AttachPlugin( PluginInterface *plugin ) { (void)plugin; }
	virtual void DetachPlugin( PluginInterface *messageHandler ) { (void)messageHandler; }
	virtual void PushBackPacket( Packet *packet, bool pushAtHead ) { (void)packet; (void)pushAtHead; }
	virtual void SetRouterInterface( RouterInterface *routerInterface ) { (void)routerInterface; }
	virtual void RemoveRouterInterface( RouterInterface *routerInterface ) { (void)routerInterface; }
	virtual Packet* AllocatePacket(unsigned dataSize) { (void)dataSize; return nullptr; }
	virtual void ApplyNetworkSimulator( double maxSendBPS, unsigned short minExtraPing, unsigned short extraPingVariance) { (void)maxSendBPS; (void)minExtraPing; (void)extraPingVariance; }
	virtual void SetPerConnectionOutgoingBandwidthLimit( unsigned maxBitsPerSecond ) { (void)maxBitsPerSecond; }
	virtual bool IsNetworkSimulatorActive( void ) { return false; }
	virtual void UseUserSocket( int socket, bool haveRakNetCloseSocket, unsigned connectionSocketIndex) { (void)socket; (void)haveRakNetCloseSocket; (void)connectionSocketIndex; }
	virtual void RebindSocketAddress(unsigned connectionSocketIndex, SocketDescriptor &sd) { (void)connectionSocketIndex; (void)sd; }
	virtual RakNetStatistics * const GetStatistics( const SystemAddress systemAddress, RakNetStatistics *rns=0 ) { (void)systemAddress; (void)rns; return nullptr; }
	virtual char *GetRPCString( const char *data, const BitSize_t bitSize, const SystemAddress systemAddress) { (void)data; (void)bitSize; (void)systemAddress; return nullptr; }
	virtual bool SendOutOfBand(const char *host, unsigned short remotePort, MessageID header, const char *data, BitSize_t dataLength, unsigned connectionSocketIndex=0 ) { (void)host; (void)remotePort; (void)header; (void)data; (void)dataLength; (void)connectionSocketIndex; return false; }
};

static RakPeerStub s_RakPeerStub;

// ---------------------------------------------------------------------------
// RakNetworkFactory Stubs
// ---------------------------------------------------------------------------
RakPeerInterface* RakNetworkFactory::GetRakPeerInterface( void )
{
	return &s_RakPeerStub;
}

void RakNetworkFactory::DestroyRakPeerInterface( RakPeerInterface* i )
{
	(void)i;
}
