/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2023 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#if !defined( DMAP )
	#include "../renderer/Image.h"
	#include "../renderer/DXT/DXTCodec.h"
	#include "../renderer/Color/ColorSpace.h"
	#include "../renderer/CmdlineProgressbar.h"
	#include "../renderer/NormalVariance.h"		// TRACK J ( WP-J12c ): R_NormalVarianceClearRedBlue
#endif

/*

GUIs and script remain separately parsed

Following a parse, all referenced media (and other decls) will have been touched.

sinTable and cosTable are required for the rotate material keyword to function

A new FindType on a purged decl will cause it to be reloaded, but a stale pointer to a purged
decl will look like a defaulted decl.

Moving a decl from one file to another will not be handled correctly by a reload, the material
will be defaulted.

NULL or empty decl names will always return NULL
	Should probably make a default decl for this

Decls are initially created without a textSource
A parse without textSource set should always just call MakeDefault()
A parse that has an error should internally call MakeDefault()
A purge does nothing to a defaulted decl

Should we have a "purged" media state separate from the "defaulted" media state?

reloading over a decl name that was defaulted

reloading over a decl name that was valid

missing reload over a previously explicit definition

*/

#define USE_COMPRESSED_DECLS
//#define GET_HUFFMAN_FREQUENCIES

class idDeclType
{
public:
	idStr						typeName;
	declType_t					type;
	idDecl* 					( *allocator )();
};

class idDeclFolder
{
public:
	idStr						folder;
	idStr						extension;
	declType_t					defaultType;
};

class idDeclFile;

class idDeclLocal : public idDeclBase
{
	friend class idDeclFile;
	friend class idDeclManagerLocal;

public:
	idDeclLocal();
	virtual 					~idDeclLocal() {};
	virtual const char* 		GetName() const;
	virtual declType_t			GetType() const;
	virtual declState_t			GetState() const;
	virtual bool				IsImplicit() const;
	virtual bool				IsValid() const;
	virtual void				Invalidate();
	virtual void				Reload();
	virtual void				EnsureNotPurged();
	virtual int					Index() const;
	virtual int					GetLineNum() const;
	virtual const char* 		GetFileName() const;
	virtual size_t				Size() const;
	virtual void				GetText( char* text ) const;
	virtual int					GetTextLength() const;
	virtual void				SetText( const char* text );
	virtual bool				ReplaceSourceFileText();
	virtual bool				SourceFileChanged() const;
	virtual void				MakeDefault();
	virtual bool				EverReferenced() const;
	virtual ID_TIME_T			GetSourceFileTimestamp() const; // RB
	//puncho start - content check (P1-A3b, K45, K38)
	virtual unsigned int		GetTextCRC() const;
	virtual int					GetLayer() const;
	//puncho end

protected:
	virtual bool				SetDefaultText();
	virtual const char* 		DefaultDefinition() const;
	virtual bool				Parse( const char* text, const int textLength, bool allowBinaryVersion );
	virtual void				FreeData();
	virtual void				List() const;
	virtual void				Print() const;

protected:
	void						AllocateSelf();

	// Parses the decl definition.
	// After calling parse, a decl will be guaranteed usable.
	void						ParseLocal();

	// Does a MakeDefualt, but flags the decl so that it
	// will Parse() the next time the decl is found.
	void						Purge();

	// Set textSource possible with compression.
	void						SetTextLocal( const char* text, const int length );

private:
	idDecl* 					self;

	idStr						name;					// name of the decl
	char* 						textSource;				// decl text definition
	int							textLength;				// length of textSource
	int							compressedLength;		// compressed length
	idDeclFile* 				sourceFile;				// source file in which the decl was defined
	int							sourceTextOffset;		// offset in source file to decl text
	int							sourceTextLength;		// length of decl text in source file
	int							sourceLine;				// this is where the actual declaration token starts
	int							checksum;				// checksum of the decl text
	unsigned int				textCRC;				//puncho - content check (P1-A3b, K45): CRC32 of the decl text, '\r' dropped
	declType_t					type;					// decl type
	declState_t					declState;				// decl state
	int							index;					// index in the per-type list
	int							lastUseLoad;			//puncho - transitions (stage 3 review): last level load period the decl was referenced in

	bool						parsedOutsideLevelLoad;	// these decls will never be purged
	bool						everReferenced;			// set to true if the decl was ever used
	bool						referencedThisLevel;	// set to true when the decl is used for the current level
	bool						purgedDefault;			// Purge left the default data in self and nothing has parsed since
	bool						redefinedInReload;		// used during file reloading to make sure a decl that has
	// its source removed will be defaulted
	idDeclLocal* 				nextInFile;				// next decl in the decl file
	int							definedLayer;			//puncho - MP-A5 (K44): the layer whose file created the decl, -1 implicit
};

class idDeclFile
{
public:
	idDeclFile();
	idDeclFile( const char* fileName, declType_t defaultType );

	void						Reload( bool force );
	//puncho start - P1-m4, P1-m5: the lowest and the serving layer that hold the file, as RegisterDeclFolder found them;
	// -1 looks them up (a reload, a new file)
	int							LoadAndParse( int lowestLayer = -1, int servingLayer = -1 );
	void						LoadLowestNames( int lowestLayer, int servingLayer );
	//puncho end

public:
	idStr						fileName;
	declType_t					defaultType;

	ID_TIME_T						timestamp;
	int							checksum;
	int							fileSize;
	int							numLines;
	int							layer;					//puncho - MP-A5 (K22, K23): the rank of the layer that serves the file
	int							firstLayer;				//puncho - MP-A5 (K44): the lowest layer that holds the file

	idDeclLocal* 				decls;
};

//puncho start - MP-A5 (K22, K23): one decl defined again in another file. The winner is the decl's current file, read
// when the report prints; the loser's file:line and layer are kept as found.
struct declConflict_t
{
	declType_t					type;
	int							index;
	idStr						loserFile;
	int							loserLine;
	int							loserLayer;
};

// MP-A5 (K44): one layer's count and CRC of the explicit names of one decl type it first defines
struct layerDeclDigest_t
{
	int							layer;
	declType_t					type;
	int							count;
	unsigned int				crc;
};
//puncho end

class idDeclManagerLocal : public idDeclManager
{
	friend class idDeclLocal;

public:
	virtual void				Init();
	virtual void				Init2();
	virtual void				InitTool();
	virtual void				Shutdown();
	virtual void				Reload( bool force );
	virtual void				BeginLevelLoad();
	virtual void				EndLevelLoad();
	virtual void				RegisterDeclType( const char* typeName, declType_t type, idDecl * ( *allocator )() );
	virtual void				RegisterDeclFolder( const char* folder, const char* extension, declType_t defaultType );
	virtual void				FinishDeclRegistration();	//puncho - MP-A5 (K23, K44)
	virtual void				GetLayerSaveHeader( idDict& header ) const;	//puncho - MP-A5 (K44)
	virtual int					GetChecksum() const;
	virtual int					GetNumDeclTypes() const;
	virtual int					GetNumDecls( declType_t type );
	virtual const char* 		GetDeclNameFromType( declType_t type ) const;
	virtual declType_t			GetDeclTypeFromName( const char* typeName ) const;
	virtual const idDecl* 		FindType( declType_t type, const char* name, bool makeDefault = true );
	virtual const idDecl* 		DeclByIndex( declType_t type, int index, bool forceParse = true );
#if defined( USE_SOUND_MIXER )
	virtual int					CopySoundNames( idList<idStr>& names );
#endif

	virtual const idDecl*		FindDeclWithoutParsing( declType_t type, const char* name, bool makeDefault = true );
	virtual void				ReloadFile( const char* filename, bool force );

	virtual void				ListType( const idCmdArgs& args, declType_t type );
	virtual void				PrintType( const idCmdArgs& args, declType_t type );

	virtual idDecl* 			CreateNewDecl( declType_t type, const char* name, const char* fileName );

	//BSM Added for the material editors rename capabilities
	virtual bool				RenameDecl( declType_t type, const char* oldName, const char* newName );

	virtual void				MediaPrint( VERIFY_FORMAT_STRING const char* fmt, ... ) ID_INSTANCE_ATTRIBUTE_PRINTF( 1, 2 );
	virtual void				WritePrecacheCommands( idFile* f );

	virtual const idMaterial* 		FindMaterial( const char* name, bool makeDefault = true );
	virtual const idMaterial* 		MaterialByIndex( int index, bool forceParse = true );

	virtual const idDeclSkin* 		FindSkin( const char* name, bool makeDefault = true );
	virtual const idDeclSkin* 		SkinByIndex( int index, bool forceParse = true );

#if !defined( DMAP )
	virtual const idSoundShader* 	FindSound( const char* name, bool makeDefault = true );
	virtual const idSoundShader* 	SoundByIndex( int index, bool forceParse = true );
	virtual const idDeclElement*	FindElement( const char* name, bool makeDefault = true );
	virtual const idDeclReaction*	FindReaction( const char* name, bool makeDefault = true );
#endif

	virtual void					Touch( const idDecl* decl );

public:
	static void					MakeNameCanonical( const char* name, char* result, int maxLength );
	idDeclLocal* 				FindTypeWithoutParsing( declType_t type, const char* name, bool makeDefault = true );

	idDeclType* 				GetDeclType( int type ) const
	{
		return declTypes[type];
	}
	const idDeclFile* 			GetImplicitDeclFile() const
	{
		return &implicitDecls;
	}

	void						ConvertPDAsToStrings( const idCmdArgs& args );

	//puncho start - MP-A5 (K22, K23)
	void						AddConflict( const idDeclLocal* decl, const char* loserFile, int loserLine, int loserLayer );
	void						RemoveConflicts( const char* loserFile );
	void						PrintConflicts() const;
	//puncho end

	idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>		reloadElements;
	idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>		reloadReactions;
	void											FlushDeferredDeclReparse();

private:
	idSysMutex					mutex;

	idList<idDeclType*, TAG_IDLIB_LIST_DECL>		declTypes;
	idList<idDeclFolder*, TAG_IDLIB_LIST_DECL>		declFolders;

	idList<idDeclFile*, TAG_IDLIB_LIST_DECL>		loadedFiles;
	idHashIndex					hashTables[DECL_MAX_TYPES];
	idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>		linearLists[DECL_MAX_TYPES];
	idDeclFile					implicitDecls;	// this holds all the decls that were created because explicit
	// text definitions were not found. Decls that became default
	// because of a parse error are not in this list.
	int							checksum;		// checksum of all loaded decl text
	int							indent;			// for MediaPrint
	bool						insideLevelLoad;
	//puncho start - MP-A5 (K23, K44)
	idList<declConflict_t>		conflicts;		// every decl defined in more than one file, rebuilt per file on reload
	// the save header, computed once after registration; plain data, since an idDict in this global object would be
	// cleared at exit after idDict's string pools are gone (an error during init exits without Shutdown)
	idStr						layerModList;
	idList<layerDeclDigest_t>	layerDigests;
	//puncho end

	static idCVar				decl_show;

private:
	static void					ListDecls_f( const idCmdArgs& args );
	static void					ListDeclConflicts_f( const idCmdArgs& args );	//puncho - MP-A5 (K23)
	static void					ReloadDecls_f( const idCmdArgs& args );
	static void					TouchDecl_f( const idCmdArgs& args );
#if defined( USE_SOUND_MIXER )
	static void					CheckSoundNames_f( const idCmdArgs& args );
#endif
	// RB begin
	static void                 ExportEntityDefsToBlender_f( const idCmdArgs& args );
	static void                 ExportMaterialsToBlender_f( const idCmdArgs& args );
	static void                 ExportEntityDefsToTrenchBroom_f( const idCmdArgs& args );
	static void                 ExportModelsToTrenchBroom_f( const idCmdArgs& args );
	static void                 ExportImagesToTrenchBroom_f( const idCmdArgs& args );

	static void                 MakeZooMapForModels_f( const idCmdArgs& args );
	// RB end

	//puncho start - content check: implicit decls by index (idDeclManager::GetImplicitDeclBits)
public:
	virtual const unsigned int*	GetImplicitDeclBits( declType_t type, int& numDecls );
	virtual void				GetExplicitDeclRange( declType_t type, int& numExplicit, int& explicitBound );

private:
	idList<unsigned int, TAG_IDLIB_LIST_DECL>		implicitBits[DECL_MAX_TYPES];
	int							implicitBitsDecls[DECL_MAX_TYPES];	// decls the bits cover; zeroed with the class's static storage
	//puncho end
};

idCVar idDeclManagerLocal::decl_show( "decl_show", "0", CVAR_SYSTEM, "set to 1 to print parses, 2 to also print references", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );

idDeclManagerLocal	declManagerLocal;
idDeclManager* 		declManager = &declManagerLocal;

/*
====================================================================================

 decl text huffman compression

====================================================================================
*/

const int MAX_HUFFMAN_SYMBOLS	= 256;

typedef struct huffmanNode_s
{
	int						symbol;
	int						frequency;
	struct huffmanNode_s* 	next;
	struct huffmanNode_s* 	children[2];
} huffmanNode_t;

typedef struct huffmanCode_s
{
	unsigned int			bits[8]; // DG: use int instead of long for 64bit compatibility
	int						numBits;
} huffmanCode_t;

// compression ratio = 64%
static int huffmanFrequencies[] =
{
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00078fb6, 0x000352a7, 0x00000002, 0x00000001, 0x0002795e, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00049600, 0x000000dd, 0x00018732, 0x0000005a, 0x00000007, 0x00000092, 0x0000000a, 0x00000919,
	0x00002dcf, 0x00002dda, 0x00004dfc, 0x0000039a, 0x000058be, 0x00002d13, 0x00014d8c, 0x00023c60,
	0x0002ddb0, 0x0000d1fc, 0x000078c4, 0x00003ec7, 0x00003113, 0x00006b59, 0x00002499, 0x0000184a,
	0x0000250b, 0x00004e38, 0x000001ca, 0x00000011, 0x00000020, 0x000023da, 0x00000012, 0x00000091,
	0x0000000b, 0x00000b14, 0x0000035d, 0x0000137e, 0x000020c9, 0x00000e11, 0x000004b4, 0x00000737,
	0x000006b8, 0x00001110, 0x000006b3, 0x000000fe, 0x00000f02, 0x00000d73, 0x000005f6, 0x00000be4,
	0x00000d86, 0x0000014d, 0x00000d89, 0x0000129b, 0x00000db3, 0x0000015a, 0x00000167, 0x00000375,
	0x00000028, 0x00000112, 0x00000018, 0x00000678, 0x0000081a, 0x00000677, 0x00000003, 0x00018112,
	0x00000001, 0x000441ee, 0x000124b0, 0x0001fa3f, 0x00026125, 0x0005a411, 0x0000e50f, 0x00011820,
	0x00010f13, 0x0002e723, 0x00003518, 0x00005738, 0x0002cc26, 0x0002a9b7, 0x0002db81, 0x0003b5fa,
	0x000185d2, 0x00001299, 0x00030773, 0x0003920d, 0x000411cd, 0x00018751, 0x00005fbd, 0x000099b0,
	0x00009242, 0x00007cf2, 0x00002809, 0x00005a1d, 0x00000001, 0x00005a1d, 0x00000001, 0x00000001,

	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
	0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001,
};

static huffmanCode_t huffmanCodes[MAX_HUFFMAN_SYMBOLS];
static huffmanNode_t* huffmanTree = NULL;
static int totalUncompressedLength = 0;
static int totalCompressedLength = 0;
static int maxHuffmanBits = 0;


/*
================
ClearHuffmanFrequencies
================
*/
void ClearHuffmanFrequencies()
{
	int i;

	for( i = 0; i < MAX_HUFFMAN_SYMBOLS; i++ )
	{
		huffmanFrequencies[i] = 1;
	}
}

/*
================
InsertHuffmanNode
================
*/
huffmanNode_t* InsertHuffmanNode( huffmanNode_t* firstNode, huffmanNode_t* node )
{
	huffmanNode_t* n, *lastNode;

	lastNode = NULL;
	for( n = firstNode; n; n = n->next )
	{
		if( node->frequency <= n->frequency )
		{
			break;
		}
		lastNode = n;
	}
	if( lastNode )
	{
		node->next = lastNode->next;
		lastNode->next = node;
	}
	else
	{
		node->next = firstNode;
		firstNode = node;
	}
	return firstNode;
}

/*
================
BuildHuffmanCode_r
================
*/
void BuildHuffmanCode_r( huffmanNode_t* node, huffmanCode_t code, huffmanCode_t codes[MAX_HUFFMAN_SYMBOLS] )
{
	if( node->symbol == -1 )
	{
		huffmanCode_t newCode = code;
		assert( code.numBits < sizeof( codes[0].bits ) * 8 );
		newCode.numBits++;
		if( code.numBits > maxHuffmanBits )
		{
			maxHuffmanBits = newCode.numBits;
		}
		BuildHuffmanCode_r( node->children[0], newCode, codes );
		newCode.bits[code.numBits >> 5] |= 1 << ( code.numBits & 31 );
		BuildHuffmanCode_r( node->children[1], newCode, codes );
	}
	else
	{
		assert( code.numBits <= sizeof( codes[0].bits ) * 8 );
		codes[node->symbol] = code;
	}
}

/*
================
FreeHuffmanTree_r
================
*/
void FreeHuffmanTree_r( huffmanNode_t* node )
{
	if( node->symbol == -1 )
	{
		FreeHuffmanTree_r( node->children[0] );
		FreeHuffmanTree_r( node->children[1] );
	}
	delete node;
}

/*
================
HuffmanHeight_r
================
*/
int HuffmanHeight_r( huffmanNode_t* node )
{
	if( node == NULL )
	{
		return -1;
	}
	int left = HuffmanHeight_r( node->children[0] );
	int right = HuffmanHeight_r( node->children[1] );
	if( left > right )
	{
		return left + 1;
	}
	return right + 1;
}

/*
================
SetupHuffman
================
*/
void SetupHuffman()
{
	int i, height;
	huffmanNode_t* firstNode, *node;
	huffmanCode_t code;

	firstNode = NULL;
	for( i = 0; i < MAX_HUFFMAN_SYMBOLS; i++ )
	{
		node = new( TAG_DECL ) huffmanNode_t;
		node->symbol = i;
		node->frequency = huffmanFrequencies[i];
		node->next = NULL;
		node->children[0] = NULL;
		node->children[1] = NULL;
		firstNode = InsertHuffmanNode( firstNode, node );
	}

	for( i = 1; i < MAX_HUFFMAN_SYMBOLS; i++ )
	{
		node = new( TAG_DECL ) huffmanNode_t;
		node->symbol = -1;
		node->frequency = firstNode->frequency + firstNode->next->frequency;
		node->next = NULL;
		node->children[0] = firstNode;
		node->children[1] = firstNode->next;
		firstNode = InsertHuffmanNode( firstNode->next->next, node );
	}

	maxHuffmanBits = 0;
	memset( &code, 0, sizeof( code ) );
	BuildHuffmanCode_r( firstNode, code, huffmanCodes );

	huffmanTree = firstNode;

	height = HuffmanHeight_r( firstNode );
	assert( maxHuffmanBits == height );
}

/*
================
ShutdownHuffman
================
*/
void ShutdownHuffman()
{
	if( huffmanTree )
	{
		FreeHuffmanTree_r( huffmanTree );
	}
}

/*
================
HuffmanCompressText
================
*/
int HuffmanCompressText( const char* text, int textLength, byte* compressed, int maxCompressedSize )
{
	int i, j;
	idBitMsg msg;

	totalUncompressedLength += textLength;

	msg.InitWrite( compressed, maxCompressedSize );
	msg.BeginWriting();
	for( i = 0; i < textLength; i++ )
	{
		const huffmanCode_t& code = huffmanCodes[( unsigned char )text[i]];
		for( j = 0; j < ( code.numBits >> 5 ); j++ )
		{
			msg.WriteBits( code.bits[j], 32 );
		}
		if( code.numBits & 31 )
		{
			msg.WriteBits( code.bits[j], code.numBits & 31 );
		}
	}

	totalCompressedLength += msg.GetSize();

	return msg.GetSize();
}

/*
================
HuffmanDecompressText
================
*/
int HuffmanDecompressText( char* text, int textLength, const byte* compressed, int compressedSize )
{
	int i, bit;
	idBitMsg msg;
	huffmanNode_t* node;

	msg.InitRead( compressed, compressedSize );
	msg.SetSize( compressedSize );
	msg.BeginReading();
	for( i = 0; i < textLength; i++ )
	{
		node = huffmanTree;
		do
		{
			bit = msg.ReadBits( 1 );
			node = node->children[bit];
		}
		while( node->symbol == -1 );
		text[i] = node->symbol;
	}
	text[i] = '\0';
	return msg.GetReadCount();
}

/*
================
ListHuffmanFrequencies_f
================
*/
void ListHuffmanFrequencies_f( const idCmdArgs& args )
{
	int		i;
	float compression;
	compression = !totalUncompressedLength ? 100 : 100 * totalCompressedLength / totalUncompressedLength;
	common->Printf( "// compression ratio = %d%%\n", ( int )compression );
	common->Printf( "static int huffmanFrequencies[] = {\n" );
	for( i = 0; i < MAX_HUFFMAN_SYMBOLS; i += 8 )
	{
		common->Printf( "\t0x%08x, 0x%08x, 0x%08x, 0x%08x, 0x%08x, 0x%08x, 0x%08x, 0x%08x,\n",
						huffmanFrequencies[i + 0], huffmanFrequencies[i + 1],
						huffmanFrequencies[i + 2], huffmanFrequencies[i + 3],
						huffmanFrequencies[i + 4], huffmanFrequencies[i + 5],
						huffmanFrequencies[i + 6], huffmanFrequencies[i + 7] );
	}
	common->Printf( "}\n" );
}

void ConvertPDAsToStrings_f( const idCmdArgs& args )
{
	declManagerLocal.ConvertPDAsToStrings( args );
}

/*
====================================================================================

 idDeclFile

====================================================================================
*/

/*
================
idDeclFile::idDeclFile
================
*/
idDeclFile::idDeclFile( const char* fileName, declType_t defaultType )
{
	this->fileName = fileName;
	this->defaultType = defaultType;
	this->timestamp = 0;
	this->checksum = 0;
	this->fileSize = 0;
	this->numLines = 0;
	this->layer = 0;			//puncho - MP-A5 (K22)
	this->firstLayer = 0;		//puncho - MP-A5 (K44)
	this->decls = NULL;
}

/*
================
idDeclFile::idDeclFile
================
*/
idDeclFile::idDeclFile()
{
	this->fileName = "<implicit file>";
	this->defaultType = DECL_MAX_TYPES;
	this->timestamp = 0;
	this->checksum = 0;
	this->fileSize = 0;
	this->numLines = 0;
	this->layer = -1;		//puncho - MP-A5 (K24): an implicit decl sits below every layer, yet wins
	this->firstLayer = -1;	//puncho - MP-A5 (K44)
	this->decls = NULL;
}

//puncho - NPA: (NP-DESIGN r1 A2, AXNPR-N-2c, AXNPR-O-9) counts the decl files parsed again (reloadDecls, a file's or a decl's
// reload): every decl in them, a stageless material such as caulk too (c_materialFrees sees only materials with stages), may
// have changed. The sound's material cache drops itself when it moves
int c_declReloads = 0;

/*
================
idDeclFile::Reload

ForceReload will cause it to reload even if the timestamp hasn't changed
================
*/
void idDeclFile::Reload( bool force )
{
	// check for an unchanged timestamp
	if( !force && timestamp != 0 )
	{
		ID_TIME_T	testTimeStamp;
		fileSystem->ReadFile( fileName, NULL, &testTimeStamp );

		if( testTimeStamp == timestamp )
		{
			return;
		}
	}

	// parse the text
	c_declReloads++;	//puncho - NPA
	LoadAndParse();
#if !defined( DMAP )
	if( defaultType == DECL_MATERIAL || defaultType == DECL_SKIN )
	{
		extern void R_SsrRtRequestWorldFlush();
		R_SsrRtRequestWorldFlush();
	}
#endif
}

/*
================
idDeclFile::LoadAndParse

This is used during both the initial load, and any reloads
================
*/
int c_savedMemory = 0;

int idDeclFile::LoadAndParse( int lowestLayer, int servingLayer )	//puncho - P1-m4
{
	int			i, numTypes;
	idLexer		src;
	idToken		token;
	int			startMarker;
	char* 		buffer;
	int			length, size;
	int			sourceLine;
	idStr		name;
	idDeclLocal* newDecl;
	bool		reparse;

	// load the text
	common->DPrintf( "...loading '%s'\n", fileName.c_str() );
	length = fileSystem->ReadFile( fileName, ( void** )&buffer, &timestamp );
	if( length == -1 )
	{
		common->FatalError( "couldn't load %s", fileName.c_str() );
		return 0;
	}

	if( !src.LoadMemory( buffer, length, fileName ) )
	{
		common->Error( "Couldn't parse %s", fileName.c_str() );
		Mem_Free( buffer );
		return 0;
	}

	// mark all the defs that were from the last reload of this file
	for( idDeclLocal* decl = decls; decl; decl = decl->nextInFile )
	{
		decl->redefinedInReload = false;
	}

	//puncho start - MP-A5 (K22, K23, K44): the layers are read on every parse, not only at registration: the one that
	// serves the file decides takeovers and is credited with the names only the served copy defines; the lowest copy's
	// own names were created in the lowest holder's bucket (LoadLowestNames, P1-m5), and a decl keeps the layer it was
	// created in, so a whole-file copy into gameFolder (ReplaceSourceFileText) moves no name. A file parsed before finds
	// its conflicts again rather than appending them twice. One layer needs no lookup, and RegisterDeclFolder passes the
	// layers it found (P1-m4).
	layer = 0;
	firstLayer = 0;
	if( servingLayer >= 0 )
	{
		firstLayer = lowestLayer;
		layer = servingLayer;
	}
	else if( fileSystem->GetNumLayers() > 1 )
	{
		idList<int> holders;
		fileSystem->GetFileLayers( fileName, holders );
		if( holders.Num() > 0 )
		{
			firstLayer = holders[0];
			layer = holders[ holders.Num() - 1 ];
		}
	}
	if( numLines > 0 )
	{
		declManagerLocal.RemoveConflicts( fileName );
	}
	//puncho end

	src.SetFlags( DECL_LEXER_FLAGS );

	checksum = MD5_BlockChecksum( buffer, length );

	fileSize = length;

	// scan through, identifying each individual declaration
	while( 1 )
	{

		startMarker = src.GetFileOffset();
		sourceLine = src.GetLineNum();

		// parse the decl type name
		if( !src.ReadToken( &token ) )
		{
			break;
		}

		declType_t identifiedType = DECL_MAX_TYPES;

		// get the decl type from the type name
		numTypes = declManagerLocal.GetNumDeclTypes();
		for( i = 0; i < numTypes; i++ )
		{
			idDeclType* typeInfo = declManagerLocal.GetDeclType( i );
			if( typeInfo != NULL && typeInfo->typeName.Icmp( token ) == 0 )
			{
				identifiedType = ( declType_t ) typeInfo->type;
				break;
			}
		}

		if( i >= numTypes )
		{

			if( token.Icmp( "{" ) == 0 )
			{

				// if we ever see an open brace, we somehow missed the [type] <name> prefix
				src.Warning( "Missing decl name" );
				src.SkipBracedSection( false );
				continue;

			}
			else
			{

				if( defaultType == DECL_MAX_TYPES )
				{
					src.Warning( "No type" );
					continue;
				}
				src.UnreadToken( &token );
				// use the default type
				identifiedType = defaultType;
			}
		}

		// now parse the name
		if( !src.ReadToken( &token ) )
		{
			src.Warning( "Type without definition at end of file" );
			break;
		}

		if( !token.Icmp( "{" ) )
		{
			// if we ever see an open brace, we somehow missed the [type] <name> prefix
			src.Warning( "Missing decl name" );
			src.SkipBracedSection( false );
			continue;
		}

		// FIXME: export decls are only used by the model exporter, they are skipped here for now
		if( identifiedType == DECL_MODELEXPORT )
		{
			src.SkipBracedSection();
			continue;
		}

		name = token;

		// make sure there's a '{'
		if( !src.ReadToken( &token ) )
		{
			src.Warning( "Type without definition at end of file" );
			break;
		}
		if( token != "{" )
		{
			src.Warning( "Expecting '{' but found '%s'", token.c_str() );
			continue;
		}
		src.UnreadToken( &token );

		// now take everything until a matched closing brace
		src.SkipBracedSection();
		size = src.GetFileOffset() - startMarker;

		// look it up, possibly getting a newly created default decl
		reparse = false;
		newDecl = declManagerLocal.FindTypeWithoutParsing( identifiedType, name, false );
		if( newDecl )
		{
			// update the existing copy
			if( newDecl->sourceFile != this || newDecl->redefinedInReload )
			{
				//puncho start - MP-A5 (K22): a higher layer takes an explicit decl over and keeps its index. It leaves
				// the old file's list, so a reload of the losing file cannot default it, and gets the new text below.
				// Against an implicit decl, or within the same or a lower layer, the first definition wins.
				idDeclFile* oldFile = newDecl->sourceFile;
				if( oldFile == this || oldFile == declManagerLocal.GetImplicitDeclFile() || layer <= oldFile->layer )
				{
					src.Warning( "%s '%s' previously defined at %s:%i", declManagerLocal.GetDeclNameFromType( identifiedType ),
								 name.c_str(), newDecl->sourceFile->fileName.c_str(), newDecl->sourceLine );
					declManagerLocal.AddConflict( newDecl, fileName, sourceLine, layer );
					continue;
				}
				declManagerLocal.AddConflict( newDecl, oldFile->fileName, newDecl->sourceLine, oldFile->layer );
				for( idDeclLocal** link = &oldFile->decls; *link != NULL; link = &( *link )->nextInFile )
				{
					if( *link == newDecl )
					{
						*link = newDecl->nextInFile;
						break;
					}
				}
				newDecl->nextInFile = this->decls;
				this->decls = newDecl;
				//puncho end
			}
			if( newDecl->declState != DS_UNPARSED )
			{
				reparse = true;
			}
		}
		else
		{
			// allow it to be created as a default, then add it to the per-file list
			newDecl = declManagerLocal.FindTypeWithoutParsing( identifiedType, name, true );
			newDecl->nextInFile = this->decls;
			this->decls = newDecl;
			newDecl->definedLayer = layer;	//puncho - MP-A5 (K44), P1-m5: a name only the served copy defines is the serving layer's
		}

		newDecl->redefinedInReload = true;

		if( newDecl->textSource )
		{
			Mem_Free( newDecl->textSource );
			newDecl->textSource = NULL;
		}

		newDecl->SetTextLocal( buffer + startMarker, size );
		newDecl->sourceFile = this;
		newDecl->sourceTextOffset = startMarker;
		newDecl->sourceTextLength = size;
		newDecl->sourceLine = sourceLine;
		newDecl->declState = DS_UNPARSED;

		// if it is currently in use, reparse it immedaitely (except element/reaction which defer to two-pass post-scan)
		if( reparse )
		{
			if( identifiedType == DECL_ELEMENT )
			{
				declManagerLocal.reloadElements.Append( newDecl );
			}
			else if( identifiedType == DECL_REACTION )
			{
				declManagerLocal.reloadReactions.Append( newDecl );
			}
			else
			{
				newDecl->ParseLocal();
			}
		}
	}

	numLines = src.GetLineNum();

	Mem_Free( buffer );

	// any defs that weren't redefinedInReload should now be defaulted
	for( idDeclLocal* decl = decls ; decl ; decl = decl->nextInFile )
	{
		if( decl->redefinedInReload == false )
		{
			//puncho start - P1-m5: a name a lower copy defines and the served copy drops keeps its index, defaulted
			if( firstLayer < layer )
			{
				common->Warning( "%s '%s': the copy of %s that %s serves drops it; it keeps its index, defaulted", declManagerLocal.GetDeclNameFromType( decl->type ),
								 decl->name.c_str(), fileName.c_str(), fileSystem->GetLayerName( layer ) );
			}
			//puncho end
			decl->MakeDefault();
			decl->sourceTextOffset = decl->sourceFile->fileSize;
			decl->sourceTextLength = 0;
			decl->sourceLine = decl->sourceFile->numLines;
		}
	}

	return checksum;
}

//puncho start - P1-m5
/*
================
idDeclFile::LoadLowestNames

The first of two passes over a file that more than one layer holds, run in the lowest holder's bucket of
RegisterDeclFolder. It creates only the names that layer's own copy defines, in its order, linked into this file and
credited to that layer, so names a higher copy adds cannot number themselves among a lower layer's decls. The served
copy then loads in the serving layer's bucket (LoadAndParse): these decls get its text there, and the names it alone
defines are created there. A name an earlier file already holds is left to that pass, which decides as for any
duplicate. The text is skimmed for type and name only; the served copy's pass reports its faults.
================
*/
void idDeclFile::LoadLowestNames( int lowestLayer, int servingLayer )
{
	// a later file of a lower bucket that defines one of these names meets the serving layer, as when the served copy
	// loaded here whole
	firstLayer = lowestLayer;
	layer = servingLayer;

	idFile* f = fileSystem->OpenFileReadFromLayer( fileName, lowestLayer );
	if( f == NULL )
	{
		return;
	}
	const int length = f->Length();
	idTempArray<char> text( length + 1 );
	f->Read( text.Ptr(), length );
	text[length] = '\0';
	fileSystem->CloseFile( f );

	idLexer src;
	if( !src.LoadMemory( text.Ptr(), length, fileName ) )
	{
		return;
	}
	src.SetFlags( DECL_LEXER_FLAGS | LEXFL_NOERRORS | LEXFL_NOWARNINGS );

	idToken token;
	const int numTypes = declManagerLocal.GetNumDeclTypes();
	while( 1 )
	{
		const int sourceLine = src.GetLineNum();

		// the type name, or the folder's default type
		if( !src.ReadToken( &token ) )
		{
			break;
		}
		declType_t identifiedType = DECL_MAX_TYPES;
		for( int i = 0; i < numTypes; i++ )
		{
			idDeclType* typeInfo = declManagerLocal.GetDeclType( i );
			if( typeInfo != NULL && typeInfo->typeName.Icmp( token ) == 0 )
			{
				identifiedType = ( declType_t ) typeInfo->type;
				break;
			}
		}
		if( identifiedType == DECL_MAX_TYPES )
		{
			if( token.Icmp( "{" ) == 0 )
			{
				src.SkipBracedSection( false );
				continue;
			}
			if( defaultType == DECL_MAX_TYPES )
			{
				continue;
			}
			src.UnreadToken( &token );
			identifiedType = defaultType;
		}

		// the name, then everything up to the matched closing brace, as LoadAndParse reads them
		if( !src.ReadToken( &token ) )
		{
			break;
		}
		if( token.Icmp( "{" ) == 0 )
		{
			src.SkipBracedSection( false );
			continue;
		}
		if( identifiedType == DECL_MODELEXPORT )
		{
			src.SkipBracedSection();
			continue;
		}
		const idStr name = token;
		if( !src.ReadToken( &token ) )
		{
			break;
		}
		if( token != "{" )
		{
			continue;
		}
		src.UnreadToken( &token );
		src.SkipBracedSection();

		if( declManagerLocal.FindTypeWithoutParsing( identifiedType, name, false ) != NULL )
		{
			continue;
		}
		idDeclLocal* newDecl = declManagerLocal.FindTypeWithoutParsing( identifiedType, name, true );
		newDecl->nextInFile = decls;
		decls = newDecl;
		newDecl->sourceFile = this;
		newDecl->sourceLine = sourceLine;
		newDecl->definedLayer = lowestLayer;
	}
}
//puncho end

/*
====================================================================================

 idDeclManagerLocal

====================================================================================
*/

const char* listDeclStrings[] = { "current", "all", "ever", NULL };

#if !defined( DMAP )
static void PrintElement_f( const idCmdArgs& args )
{
	if( args.Argc() >= 2 )
	{
		declManager->FindElement( args.Argv( 1 ), false );
	}
	declManager->PrintType( args, DECL_ELEMENT );
}

static void PrintReaction_f( const idCmdArgs& args )
{
	if( args.Argc() >= 2 )
	{
		declManager->FindReaction( args.Argv( 1 ), false );
	}
	declManager->PrintType( args, DECL_REACTION );
}
#endif

/*
===================
idDeclManagerLocal::Init
===================
*/
void idDeclManagerLocal::Init()
{
	common->Printf( "----- Initializing Decls -----\n" );

	checksum = 0;

#ifdef USE_COMPRESSED_DECLS
	SetupHuffman();
#endif

#ifdef GET_HUFFMAN_FREQUENCIES
	ClearHuffmanFrequencies();
#endif

	// decls used throughout the engine
	RegisterDeclType( "table",				DECL_TABLE,			idDeclAllocator<idDeclTable> );
	RegisterDeclType( "material",			DECL_MATERIAL,		idDeclAllocator<idMaterial> );
	RegisterDeclType( "skin",				DECL_SKIN,			idDeclAllocator<idDeclSkin> );
	RegisterDeclType( "entityDef",			DECL_ENTITYDEF,		idDeclAllocator<idDeclEntityDef> );

#if !defined( DMAP )
	RegisterDeclType( "sound",				DECL_SOUND,			idDeclAllocator<idSoundShader> );
	RegisterDeclType( "mapDef",				DECL_MAPDEF,		idDeclAllocator<idDeclEntityDef> );
	RegisterDeclType( "fx",					DECL_FX,			idDeclAllocator<idDeclFX> );
	RegisterDeclType( "particle",			DECL_PARTICLE,		idDeclAllocator<idDeclParticle> );
	RegisterDeclType( "articulatedFigure",	DECL_AF,			idDeclAllocator<idDeclAF> );
	RegisterDeclType( "pda",				DECL_PDA,			idDeclAllocator<idDeclPDA> );
	RegisterDeclType( "email",				DECL_EMAIL,			idDeclAllocator<idDeclEmail> );
	RegisterDeclType( "video",				DECL_VIDEO,			idDeclAllocator<idDeclVideo> );
	RegisterDeclType( "audio",				DECL_AUDIO,			idDeclAllocator<idDeclAudio> );
	RegisterDeclType( "element",			DECL_ELEMENT,		idDeclAllocator<idDeclElement> );
	RegisterDeclType( "reaction",			DECL_REACTION,		idDeclAllocator<idDeclReaction> );
#endif

	RegisterDeclFolder( "materials",		".mtr",				DECL_MATERIAL );

#if !defined( DMAP )
	RegisterDeclFolder( "decls",			".decl",			DECL_ELEMENT );
	// add console commands
	cmdSystem->AddCommand( "listDecls", ListDecls_f, CMD_FL_SYSTEM, "lists all decls" );
	cmdSystem->AddCommand( "listDeclConflicts", ListDeclConflicts_f, CMD_FL_SYSTEM, "lists every decl defined in more than one file, with the winner first" );	//puncho - MP-A5 (K23)

	cmdSystem->AddCommand( "reloadDecls", ReloadDecls_f, CMD_FL_SYSTEM, "reloads decls" );
	cmdSystem->AddCommand( "touch", TouchDecl_f, CMD_FL_SYSTEM, "touches a decl" );

	cmdSystem->AddCommand( "listTables", idListDecls_f<DECL_TABLE>, CMD_FL_SYSTEM, "lists tables", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listMaterials", idListDecls_f<DECL_MATERIAL>, CMD_FL_SYSTEM, "lists materials", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listSkins", idListDecls_f<DECL_SKIN>, CMD_FL_SYSTEM, "lists skins", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listSoundShaders", idListDecls_f<DECL_SOUND>, CMD_FL_SYSTEM, "lists sound shaders", idCmdSystem::ArgCompletion_String<listDeclStrings> );
#if defined( USE_SOUND_MIXER )
	cmdSystem->AddCommand( "dle_checkNames", CheckSoundNames_f, CMD_FL_SYSTEM, "checks the sound editor's name copy against the decl registry (dle_checkNames [wrong])" );
#endif

	cmdSystem->AddCommand( "listEntityDefs", idListDecls_f<DECL_ENTITYDEF>, CMD_FL_SYSTEM, "lists entity defs", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listFX", idListDecls_f<DECL_FX>, CMD_FL_SYSTEM, "lists FX systems", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listParticles", idListDecls_f<DECL_PARTICLE>, CMD_FL_SYSTEM, "lists particle systems", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listAF", idListDecls_f<DECL_AF>, CMD_FL_SYSTEM, "lists articulated figures", idCmdSystem::ArgCompletion_String<listDeclStrings> );

	cmdSystem->AddCommand( "listPDAs", idListDecls_f<DECL_PDA>, CMD_FL_SYSTEM, "lists PDAs", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listEmails", idListDecls_f<DECL_EMAIL>, CMD_FL_SYSTEM, "lists Emails", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listVideos", idListDecls_f<DECL_VIDEO>, CMD_FL_SYSTEM, "lists Videos", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listAudios", idListDecls_f<DECL_AUDIO>, CMD_FL_SYSTEM, "lists Audios", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listElements", idListDecls_f<DECL_ELEMENT>, CMD_FL_SYSTEM, "lists media elements", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listReactions", idListDecls_f<DECL_REACTION>, CMD_FL_SYSTEM, "lists element reactions", idCmdSystem::ArgCompletion_String<listDeclStrings> );

	cmdSystem->AddCommand( "printTable", idPrintDecls_f<DECL_TABLE>, CMD_FL_SYSTEM, "prints a table", idCmdSystem::ArgCompletion_Decl<DECL_TABLE> );
	cmdSystem->AddCommand( "printMaterial", idPrintDecls_f<DECL_MATERIAL>, CMD_FL_SYSTEM, "prints a material", idCmdSystem::ArgCompletion_Decl<DECL_MATERIAL> );
	cmdSystem->AddCommand( "printSkin", idPrintDecls_f<DECL_SKIN>, CMD_FL_SYSTEM, "prints a skin", idCmdSystem::ArgCompletion_Decl<DECL_SKIN> );
	cmdSystem->AddCommand( "printSoundShader", idPrintDecls_f<DECL_SOUND>, CMD_FL_SYSTEM, "prints a sound shader", idCmdSystem::ArgCompletion_Decl<DECL_SOUND> );

	cmdSystem->AddCommand( "printEntityDef", idPrintDecls_f<DECL_ENTITYDEF>, CMD_FL_SYSTEM, "prints an entity def", idCmdSystem::ArgCompletion_Decl<DECL_ENTITYDEF> );
	cmdSystem->AddCommand( "printFX", idPrintDecls_f<DECL_FX>, CMD_FL_SYSTEM, "prints an FX system", idCmdSystem::ArgCompletion_Decl<DECL_FX> );
	cmdSystem->AddCommand( "printParticle", idPrintDecls_f<DECL_PARTICLE>, CMD_FL_SYSTEM, "prints a particle system", idCmdSystem::ArgCompletion_Decl<DECL_PARTICLE> );
	cmdSystem->AddCommand( "printAF", idPrintDecls_f<DECL_AF>, CMD_FL_SYSTEM, "prints an articulated figure", idCmdSystem::ArgCompletion_Decl<DECL_AF> );

	cmdSystem->AddCommand( "printPDA", idPrintDecls_f<DECL_PDA>, CMD_FL_SYSTEM, "prints an PDA", idCmdSystem::ArgCompletion_Decl<DECL_PDA> );
	cmdSystem->AddCommand( "printEmail", idPrintDecls_f<DECL_EMAIL>, CMD_FL_SYSTEM, "prints an Email", idCmdSystem::ArgCompletion_Decl<DECL_EMAIL> );
	cmdSystem->AddCommand( "printVideo", idPrintDecls_f<DECL_VIDEO>, CMD_FL_SYSTEM, "prints an Audio", idCmdSystem::ArgCompletion_Decl<DECL_VIDEO> );
	cmdSystem->AddCommand( "printAudio", idPrintDecls_f<DECL_AUDIO>, CMD_FL_SYSTEM, "prints a Video", idCmdSystem::ArgCompletion_Decl<DECL_AUDIO> );
	cmdSystem->AddCommand( "printElement", PrintElement_f, CMD_FL_SYSTEM, "prints a media element", idCmdSystem::ArgCompletion_Decl<DECL_ELEMENT> );
	cmdSystem->AddCommand( "printReaction", PrintReaction_f, CMD_FL_SYSTEM, "prints an element reaction", idCmdSystem::ArgCompletion_Decl<DECL_REACTION> );

	cmdSystem->AddCommand( "listHuffmanFrequencies", ListHuffmanFrequencies_f, CMD_FL_SYSTEM, "lists decl text character frequencies" );

	cmdSystem->AddCommand( "convertPDAsToStrings", ConvertPDAsToStrings_f, CMD_FL_SYSTEM, "Converts *.pda files to text which can be plugged into *.lang files." );

	// RB begin
	cmdSystem->AddCommand( "exportEntitiesToBlender", ExportEntityDefsToBlender_f, CMD_FL_SYSTEM, "exports all entity and model defs to _bl/entities.json" );
	cmdSystem->AddCommand( "exportMaterialsToBlender", ExportMaterialsToBlender_f, CMD_FL_SYSTEM, "exports all materials to _bl/entities.json" );
	cmdSystem->AddCommand( "exportFGD", ExportEntityDefsToTrenchBroom_f, CMD_FL_SYSTEM, "exports all entity and model defs to _tb/fgd/DOOM-3-*.fgd, then quits the engine; the light class also declares the engine's light_* and emit_* keys; schema drift goes to _tb/fgd/schema-drift.txt" );
	cmdSystem->AddCommand( "exportModelsToTrenchBroom", ExportModelsToTrenchBroom_f, CMD_FL_SYSTEM, "exports all generated models like blwo, base .. to _tb/*.obj" );
	cmdSystem->AddCommand( "exportImagesToTrenchBroom", ExportImagesToTrenchBroom_f, CMD_FL_SYSTEM, "exports all generated bimages to _tb/*.png" );

	cmdSystem->AddCommand( "makeZooMapForModels", MakeZooMapForModels_f, CMD_FL_SYSTEM, "make a Source engine style zoo map with all generated models like .blwo, .base, .bmd5mesh et cetera" );
#endif
	// RB end

	common->Printf( "------------------------------\n" );
}

void idDeclManagerLocal::Init2()
{
	RegisterDeclFolder( "skins",			".skin",			DECL_SKIN );
	RegisterDeclFolder( "sound",			".sndshd",			DECL_SOUND );
}

/*
===================
idDeclManagerLocal::InitTool

RB: only called by rbdmap
===================
*/

#include "../d3xp/anim/Anim.h"

void idDeclManagerLocal::InitTool()
{
	common->Printf( "----- Initializing Decls -----\n" );

	checksum = 0;

#ifdef USE_COMPRESSED_DECLS
	SetupHuffman();
#endif

#ifdef GET_HUFFMAN_FREQUENCIES
	ClearHuffmanFrequencies();
#endif

	// decls used throughout the engine
	RegisterDeclType( "table",				DECL_TABLE,			idDeclAllocator<idDeclTable> );
	RegisterDeclType( "material",			DECL_MATERIAL,		idDeclAllocator<idMaterial> );
	RegisterDeclType( "model",				DECL_MODELDEF,		idDeclAllocator<idDeclModelDef> );
	RegisterDeclType( "export",				DECL_MODELEXPORT,	idDeclAllocator<idDecl> );
	RegisterDeclType( "skin",				DECL_SKIN,			idDeclAllocator<idDeclSkin> );
	RegisterDeclType( "entityDef",			DECL_ENTITYDEF,		idDeclAllocator<idDeclEntityDef> );
	RegisterDeclType( "mapDef",				DECL_MAPDEF,		idDeclAllocator<idDeclEntityDef> );

	RegisterDeclFolder( "materials",		".mtr",				DECL_MATERIAL );
	RegisterDeclFolder( "skins",			".skin",			DECL_SKIN );
	RegisterDeclFolder( "def",				".def",				DECL_ENTITYDEF );

	common->Printf( "------------------------------\n" );
}

/*
===================
idDeclManagerLocal::Shutdown
===================
*/
void idDeclManagerLocal::Shutdown()
{
	int			i, j;
	idDeclLocal* decl;

	// free decls
	for( i = 0; i < DECL_MAX_TYPES; i++ )
	{
		for( j = 0; j < linearLists[i].Num(); j++ )
		{
			decl = linearLists[i][j];
			if( decl->self != NULL )
			{
				decl->self->FreeData();
				delete decl->self;
			}
			if( decl->textSource )
			{
				Mem_Free( decl->textSource );
				decl->textSource = NULL;
			}
			delete decl;
		}
		linearLists[i].Clear();
		hashTables[i].Free();
	}

	// free decl files
	reloadElements.Clear();
	reloadReactions.Clear();
	loadedFiles.DeleteContents( true );
	conflicts.Clear();			//puncho - MP-A5 (K23)
	layerModList.Clear();		//puncho - MP-A5 (K44)
	layerDigests.Clear();

	// free the decl types and folders
	declTypes.DeleteContents( true );
	declFolders.DeleteContents( true );

#ifdef USE_COMPRESSED_DECLS
	ShutdownHuffman();
#endif
}

/*
===================
idDeclManagerLocal::Reload
===================
*/
void idDeclManagerLocal::FlushDeferredDeclReparse()
{
	for( int i = 0; i < reloadElements.Num(); i++ )
	{
		if( reloadElements[i]->declState == DS_UNPARSED )
		{
			reloadElements[i]->ParseLocal();
		}
	}
	reloadElements.Clear();
	for( int i = 0; i < reloadReactions.Num(); i++ )
	{
		if( reloadReactions[i]->declState == DS_UNPARSED )
		{
			reloadReactions[i]->ParseLocal();
		}
	}
	reloadReactions.Clear();
}

void idDeclManagerLocal::Reload( bool force )
{
	fileSystem->ClearLayerSets();	//puncho - P1-M2: a copy added to or removed from a layer since startup decides the takeovers
	for( int i = 0; i < loadedFiles.Num(); i++ )
	{
		loadedFiles[i]->Reload( force );
	}
	FlushDeferredDeclReparse();
#if !defined( DMAP )
	extern void R_SsrRtRequestWorldFlush();
	R_SsrRtRequestWorldFlush();
#endif
}

/*
===================
idDeclManagerLocal::BeginLevelLoad
===================
*/
static idCVar decl_keepInWorld( "decl_keepInWorld", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "retain parsed decls: 1 game-driven, 2 all except save loads", 0, 2 );
static thread_local int declParsingType = -1;
static int declParsedCount, declTouchMissing;
static int declLevelLoadCount;
static bool declMissingReported[DECL_MAX_TYPES];

void DeclMediaLookup()
{
	if( !decl_keepInWorld.GetInteger() || declParsingType < 0 )
	{
		return;
	}
	switch( declParsingType )
	{
		case DECL_MATERIAL: case DECL_SOUND: case DECL_PARTICLE: case DECL_SKIN:
		case DECL_MAPDEF: case DECL_ENTITYDEF: case DECL_MODELDEF: case DECL_FX: case DECL_VIDEO: case DECL_AUDIO: case DECL_PDA:
		case DECL_ELEMENT: case DECL_REACTION:
			return;
	}
	declTouchMissing++;
	if( !declMissingReported[declParsingType] )
	{
		declMissingReported[declParsingType] = true;
		common->Warning( "decl_touch_missing: %s", declManager->GetDeclNameFromType( ( declType_t )declParsingType ) );
	}
}

void idDeclManagerLocal::BeginLevelLoad()
{
	declParsedCount = declTouchMissing = 0;
	memset( declMissingReported, 0, sizeof( declMissingReported ) );
	const bool keep = ( decl_keepInWorld.GetInteger() == 1 && common->IsGameDrivenLoad() ) || ( decl_keepInWorld.GetInteger() == 2 && !common->IsSaveGameLoad() );
	common->Printf( "DECLCACHE keep=%d\n", keep );
	insideLevelLoad = true;
	//puncho - transitions (stage 3 review): a retained decl is purged once unused for the asset grace (at least one load
	// period), as the image, model, sample and GUI managers age theirs; it had no age bound
	declLevelLoadCount++;
	const int keepLoads = Max( 1, common->LevelKeepGrace() );

	// clear all the referencedThisLevel flags and purge all the data
	// so the next reference will cause a reparse
	for( int i = 0; i < DECL_MAX_TYPES; i++ )
	{
		int	num = linearLists[i].Num();
		// a decl that no Find has parsed since the last load's purge still holds its default data: parsing the default text
		// again changes nothing in it. The first purge of each type is always made, for what a type's default parse touches
		// ( the default sound sample, model and material are referenced in this load by it ); every later one of the type
		// would touch the same
		bool defaultParsed = false;
		for( int j = 0 ; j < num ; j++ )
		{
			idDeclLocal* decl = linearLists[i][j];
			bool purge = true;
			if( keep )
			{
				if( decl->referencedThisLevel )
				{
					decl->lastUseLoad = declLevelLoadCount - 1;
				}
				purge = ( declLevelLoadCount - decl->lastUseLoad > keepLoads );
			}
			if( !purge || decl->parsedOutsideLevelLoad )
			{
				// kept; one parsed outside a level load keeps its flag, as Purge leaves it
				decl->referencedThisLevel = purge ? decl->referencedThisLevel : false;
			}
			else if( defaultParsed && decl->purgedDefault && decl->declState == DS_UNPARSED )
			{
				decl->referencedThisLevel = false;
			}
			else
			{
				decl->Purge();
				defaultParsed = true;
			}
		}
	}
}

/*
===================
idDeclManagerLocal::EndLevelLoad
===================
*/
void idDeclManagerLocal::EndLevelLoad()
{
	common->ReportTransitionMetric( TRANSITION_DECL_PARSED, declParsedCount );
	common->Printf( "DECLCACHE decl_parsed=%d decl_touch_missing=%d\n", declParsedCount, declTouchMissing );
	insideLevelLoad = false;

	// we don't need to do anything here, but the image manager, model manager,
	// and sound sample manager will need to free media that was not referenced
}

/*
===================
idDeclManagerLocal::RegisterDeclType
===================
*/
void idDeclManagerLocal::RegisterDeclType( const char* typeName, declType_t type, idDecl * ( *allocator )() )
{
	idDeclType* declType;

	if( type < declTypes.Num() && declTypes[( int )type] )
	{
		common->Warning( "idDeclManager::RegisterDeclType: type '%s' already exists", typeName );
		return;
	}

	declType = new( TAG_DECL ) idDeclType;
	declType->typeName = typeName;
	declType->type = type;
	declType->allocator = allocator;

	if( ( int )type + 1 > declTypes.Num() )
	{
		declTypes.AssureSize( ( int )type + 1, NULL );
	}
	declTypes[type] = declType;
}

/*
===================
idDeclManagerLocal::RegisterDeclFolder
===================
*/
void idDeclManagerLocal::RegisterDeclFolder( const char* folder, const char* extension, declType_t defaultType )
{
	int i, j;
	idStr fileName;
	idDeclFolder* declFolder;
	idFileList* fileList;
	idDeclFile* df;

	// check whether this folder / extension combination already exists
	for( i = 0; i < declFolders.Num(); i++ )
	{
		if( declFolders[i]->folder.Icmp( folder ) == 0 && declFolders[i]->extension.Icmp( extension ) == 0 )
		{
			break;
		}
	}
	if( i < declFolders.Num() )
	{
		declFolder = declFolders[i];
	}
	else
	{
		declFolder = new( TAG_DECL ) idDeclFolder;
		declFolder->folder = folder;
		declFolder->extension = extension;
		declFolder->defaultType = defaultType;
		declFolders.Append( declFolder );
	}

	// scan for decl files
	fileList = fileSystem->ListFiles( declFolder->folder, declFolder->extension, true );

	//puncho start - MP-A5 (K22a): an index is the creation order, so the folder loads layer by layer: first the sorted
	// files whose lowest holding layer is base, then those first held by layer 1, and so on. A decl's index then depends
	// only on the layers at or below the one that first defines it, an override always meets the decl it replaces, and
	// a mod's new decls follow every lower layer's. With one layer the order is the sorted list.
	// P1-m5: a file more than one layer holds loads in two passes, the lowest copy's names in the lowest holder's bucket
	// (LoadLowestNames), then the served copy in the serving layer's, which credits its new names to that layer. So a
	// shadow copy that adds a decl renumbers nothing below it. P1-m4: the layers found here are passed down.
	const int numLayers = fileSystem->GetNumLayers();
	idList<int> fileLayers;		// the lowest layer that holds each file
	idList<int> fileServing;	// the layer that serves it
	idList<int> holders;
	fileLayers.SetNum( fileList->GetNumFiles() );
	fileServing.SetNum( fileList->GetNumFiles() );
	for( i = 0; i < fileList->GetNumFiles(); i++ )
	{
		fileLayers[i] = 0;
		fileServing[i] = 0;
		if( numLayers > 1 )
		{
			fileSystem->GetFileLayers( declFolder->folder + "/" + fileList->GetFile( i ), holders );
			if( holders.Num() > 0 )
			{
				fileLayers[i] = holders[0];
				fileServing[i] = holders[ holders.Num() - 1 ];
			}
		}
	}

	// load and parse decl files
	for( int layer = 0; layer < numLayers; layer++ )
	{
		for( i = 0; i < fileList->GetNumFiles(); i++ )
		{
			const bool lowestPass = ( fileLayers[i] == layer && fileServing[i] != layer );
			if( !lowestPass && fileServing[i] != layer )
			{
				continue;
			}
			fileName = declFolder->folder + "/" + fileList->GetFile( i );

			// check whether this file has already been loaded
			for( j = 0; j < loadedFiles.Num(); j++ )
			{
				if( fileName.Icmp( loadedFiles[j]->fileName ) == 0 )
				{
					break;
				}
			}
			if( j < loadedFiles.Num() )
			{
				df = loadedFiles[j];
			}
			else
			{
				df = new( TAG_DECL ) idDeclFile( fileName, defaultType );
				loadedFiles.Append( df );
			}
			if( lowestPass )
			{
				df->LoadLowestNames( fileLayers[i], fileServing[i] );
			}
			else
			{
				df->LoadAndParse( fileLayers[i], fileServing[i] );
			}
		}
	}
	//puncho end

	fileSystem->FreeFileList( fileList );
}

/*
===================
idDeclManagerLocal::GetChecksum
===================
*/
int idDeclManagerLocal::GetChecksum() const
{
	int i, j, total, num;
	int* checksumData;

	// get the total number of decls
	total = 0;
	for( i = 0; i < DECL_MAX_TYPES; i++ )
	{
		total += linearLists[i].Num();
	}

	checksumData = ( int* ) _alloca16( total * 2 * sizeof( int ) );

	total = 0;
	for( i = 0; i < DECL_MAX_TYPES; i++ )
	{
		declType_t type = ( declType_t ) i;

		// FIXME: not particularly pretty but PDAs and associated decls are localized and should not be checksummed
		if( type == DECL_PDA || type == DECL_VIDEO || type == DECL_AUDIO || type == DECL_EMAIL )
		{
			continue;
		}

		num = linearLists[i].Num();
		for( j = 0; j < num; j++ )
		{
			idDeclLocal* decl = linearLists[i][j];

			if( decl->sourceFile == &implicitDecls )
			{
				continue;
			}

			checksumData[total * 2 + 0] = total;
			checksumData[total * 2 + 1] = decl->checksum;
			total++;
		}
	}

	LittleRevBytes( checksumData, sizeof( int ), total * 2 );
	return MD5_BlockChecksum( checksumData, total * 2 * sizeof( int ) );
}

/*
===================
idDeclManagerLocal::GetNumDeclTypes
===================
*/
int idDeclManagerLocal::GetNumDeclTypes() const
{
	return declTypes.Num();
}

/*
===================
idDeclManagerLocal::GetDeclNameFromType
===================
*/
const char* idDeclManagerLocal::GetDeclNameFromType( declType_t type ) const
{
	int typeIndex = ( int )type;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL )
	{
		common->FatalError( "idDeclManager::GetDeclNameFromType: bad type: %i", typeIndex );
	}
	return declTypes[typeIndex]->typeName;
}

/*
===================
idDeclManagerLocal::GetDeclTypeFromName
===================
*/
declType_t idDeclManagerLocal::GetDeclTypeFromName( const char* typeName ) const
{
	int i;

	for( i = 0; i < declTypes.Num(); i++ )
	{
		if( declTypes[i] && declTypes[i]->typeName.Icmp( typeName ) == 0 )
		{
			return ( declType_t )declTypes[i]->type;
		}
	}
	return DECL_MAX_TYPES;
}

/*
=================
idDeclManagerLocal::FindType

External users will always cause the decl to be parsed before returning
=================
*/
static thread_local int declFindDepth = 0;

const idDecl* idDeclManagerLocal::FindType( declType_t type, const char* name, bool makeDefault )
{
	if( type == DECL_MATERIAL || type == DECL_SOUND || type == DECL_MODELDEF || type == DECL_SKIN || type == DECL_PARTICLE || type == DECL_FX || type == DECL_PDA || type == DECL_VIDEO || type == DECL_AUDIO )
	{
		DeclMediaLookup();
	}
	idDeclLocal* decl;

	// Avoid POSIX PTHREAD_MUTEX_ERRORCHECK EDEADLK / premature unlock on re-entrant lookups (e.g. reaction -> element)
	struct declFindLock_t
	{
		idSysMutex& mtx;
		bool owned;
		declFindLock_t( idSysMutex& m ) : mtx( m ), owned( declFindDepth == 0 )
		{
			if( owned )
			{
				mtx.Lock();
			}
			declFindDepth++;
		}
		~declFindLock_t()
		{
			declFindDepth--;
			if( owned )
			{
				mtx.Unlock();
			}
		}
	} cs( mutex );

	if( !name || !name[0] )
	{
		name = "_emptyName";
		//common->Warning( "idDeclManager::FindType: empty %s name", GetDeclType( (int)type )->typeName.c_str() );
	}

	decl = FindTypeWithoutParsing( type, name, makeDefault );
	if( !decl )
	{
		return NULL;
	}

	decl->AllocateSelf();

	const bool retainedParsed = decl->declState == DS_PARSED;

	// if it hasn't been parsed yet, parse it now
	if( decl->declState == DS_UNPARSED )
	{
		// GK: Let's hope I didn't break anything important with that
		// RB answer: this should be no issue with Vulkan but could remain a problem with OpenGL
#if 0
		if( !idLib::IsMainThread() )
		{
			// we can't load images from a background thread on OpenGL,
			// the renderer on the main thread should parse it if needed
			idLib::Error( "Attempted to load %s decl '%s' from game thread!", GetDeclNameFromType( type ), name );
		}
#endif
		// Recursive media references must not touch a declaration being parsed.
		decl->referencedThisLevel = true;
		decl->ParseLocal();

		// SRS - set non-purgeable flag only after ParseLocal(), don't reset if declState is parsed or defaulted
		decl->parsedOutsideLevelLoad = !insideLevelLoad;
	}

	// Mark before touching: skins, materials and alternate sounds may form cycles.
	if( decl_keepInWorld.GetInteger() && retainedParsed && !decl->referencedThisLevel )
	{
		decl->referencedThisLevel = true;
		decl->self->TouchMedia();
	}
	// mark it as referenced
	decl->referencedThisLevel = true;
	decl->everReferenced = true;

	return decl->self;
}

/*
===============
idDeclManagerLocal::FindDeclWithoutParsing
===============
*/
const idDecl* idDeclManagerLocal::FindDeclWithoutParsing( declType_t type, const char* name, bool makeDefault )
{
	idDeclLocal* decl;
	decl = FindTypeWithoutParsing( type, name, makeDefault );
	if( decl )
	{
		return decl->self;
	}
	return NULL;
}

/*
===============
idDeclManagerLocal::ReloadFile
===============
*/
void idDeclManagerLocal::ReloadFile( const char* filename, bool force )
{
	for( int i = 0; i < loadedFiles.Num(); i++ )
	{
		if( !loadedFiles[i]->fileName.Icmp( filename ) )
		{
			checksum ^= loadedFiles[i]->checksum;
			loadedFiles[i]->Reload( force );
			checksum ^= loadedFiles[i]->checksum;
		}
	}
	FlushDeferredDeclReparse();
#if !defined( DMAP )
	extern void R_SsrRtRequestWorldFlush();
	R_SsrRtRequestWorldFlush();
#endif
}

/*
===================
idDeclManagerLocal::GetNumDecls
===================
*/
int idDeclManagerLocal::GetNumDecls( declType_t type )
{
	int typeIndex = ( int )type;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL )
	{
		common->FatalError( "idDeclManager::GetNumDecls: bad type: %i", typeIndex );
		return 0;
	}
	return linearLists[ typeIndex ].Num();
}

/*
===================
idDeclManagerLocal::DeclByIndex
===================
*/
const idDecl* idDeclManagerLocal::DeclByIndex( declType_t type, int index, bool forceParse )
{
	int typeIndex = ( int )type;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL )
	{
		common->FatalError( "idDeclManager::DeclByIndex: bad type: %i", typeIndex );
		return NULL;
	}
	if( index < 0 || index >= linearLists[ typeIndex ].Num() )
	{
		common->Error( "idDeclManager::DeclByIndex: out of range" );
	}
	idDeclLocal* decl = linearLists[ typeIndex ][ index ];

	decl->AllocateSelf();

	if( forceParse && decl->declState == DS_UNPARSED )
	{
		decl->ParseLocal();
	}

	return decl->self;
}

#if defined( USE_SOUND_MIXER )
/*
===================
idDeclManagerLocal::CopySoundNames
===================
*/
int idDeclManagerLocal::CopySoundNames( idList<idStr>& names )
{
	int count = linearLists[ DECL_SOUND ].Num();

	names.Clear();
	for( int i = 0; i < count; i++ )
	{
		names.Append( linearLists[ DECL_SOUND ][ i ]->name );
	}
	return names.Num();
}

/*
===================
idDeclManagerLocal::CheckSoundNames_f
===================
*/
void idDeclManagerLocal::CheckSoundNames_f( const idCmdArgs& args )
{
	bool wrongMode = ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "wrong" ) == 0 );
	idList<idStr> names;
	int count = declManagerLocal.GetNumDecls( DECL_SOUND );
	int wrappersBefore = 0;
	int parsedBefore = 0;
	int wrappersAfter = 0;
	int parsedAfter = 0;

	for( int i = 0; i < count; i++ )
	{
		idDeclLocal* decl = declManagerLocal.linearLists[ DECL_SOUND ][ i ];
		if( decl->self != NULL )
		{
			wrappersBefore++;
		}
		if( decl->declState != DS_UNPARSED )
		{
			parsedBefore++;
		}
	}

	if( wrongMode )
	{
		//puncho - DLE1 (R-DLE-1): planted fault - the default forceParse in DeclByIndex parses every entry
		for( int i = 0; i < count; i++ )
		{
			names.Append( declManagerLocal.DeclByIndex( DECL_SOUND, i )->GetName() );
		}
	}
	else
	{
		declManagerLocal.CopySoundNames( names );
	}

	for( int i = 0; i < count; i++ )
	{
		idDeclLocal* decl = declManagerLocal.linearLists[ DECL_SOUND ][ i ];
		if( decl->self != NULL )
		{
			wrappersAfter++;
		}
		if( decl->declState != DS_UNPARSED )
		{
			parsedAfter++;
		}
	}

	int firstMismatch = -1;
	for( int i = 0; i < count; i++ )
	{
		if( i >= names.Num() || idStr::Cmp( declManagerLocal.linearLists[ DECL_SOUND ][ i ]->name.c_str(), names[ i ].c_str() ) != 0 )
		{
			firstMismatch = i;
			break;
		}
	}

	bool pass = ( names.Num() == count ) && ( firstMismatch == -1 ) && ( wrappersBefore == wrappersAfter ) && ( parsedBefore == parsedAfter );
	if( wrongMode )
	{
		common->Printf( "dle_checkNames wrong: %i names of %i; wrappers %i -> %i; parsed %i -> %i; first mismatch %i: %s\n", names.Num(), count, wrappersBefore, wrappersAfter, parsedBefore, parsedAfter, firstMismatch, pass ? "PASS" : "FAIL" );
	}
	else
	{
		common->Printf( "dle_checkNames: %i names of %i; wrappers %i -> %i; parsed %i -> %i; first mismatch %i: %s\n", names.Num(), count, wrappersBefore, wrappersAfter, parsedBefore, parsedAfter, firstMismatch, pass ? "PASS" : "FAIL" );
	}
}
#endif

/*
===================
idDeclManagerLocal::ListType

list*
Lists decls currently referenced

list* ever
Lists decls that have been referenced at least once since app launched

list* all
Lists every decl declared, even if it hasn't been referenced or parsed

FIXME: alphabetized, wildcards?
===================
*/
void idDeclManagerLocal::ListType( const idCmdArgs& args, declType_t type )
{
	bool all, ever;

	if( !idStr::Icmp( args.Argv( 1 ), "all" ) )
	{
		all = true;
	}
	else
	{
		all = false;
	}
	if( !idStr::Icmp( args.Argv( 1 ), "ever" ) )
	{
		ever = true;
	}
	else
	{
		ever = false;
	}

	common->Printf( "--------------------\n" );
	int printed = 0;
	int	count = linearLists[( int )type ].Num();
	for( int i = 0 ; i < count ; i++ )
	{
		idDeclLocal* decl = linearLists[( int )type ][ i ];

		if( !all && decl->declState == DS_UNPARSED )
		{
			continue;
		}

		if( !all && !ever && !decl->referencedThisLevel )
		{
			continue;
		}

		if( decl->parsedOutsideLevelLoad )
		{
			common->Printf( "!" );
		}
		else if( decl->referencedThisLevel )
		{
			common->Printf( "*" );
		}
		else if( decl->everReferenced )
		{
			common->Printf( "." );
		}
		else
		{
			common->Printf( " " );
		}
		if( decl->declState == DS_DEFAULTED )
		{
			common->Printf( "D" );
		}
		else
		{
			common->Printf( " " );
		}
		common->Printf( "%4i: ", decl->index );
		printed++;
		if( decl->declState == DS_UNPARSED )
		{
			// doesn't have any type specific data yet
			common->Printf( "%s\n", decl->GetName() );
		}
		else
		{
			decl->self->List();
		}
	}

	common->Printf( "--------------------\n" );
	common->Printf( "%i of %i %s\n", printed, count, declTypes[type]->typeName.c_str() );
}

/*
===================
idDeclManagerLocal::PrintType
===================
*/
void idDeclManagerLocal::PrintType( const idCmdArgs& args, declType_t type )
{
	// individual decl types may use additional command parameters
	if( args.Argc() < 2 )
	{
		common->Printf( "USAGE: Print<decl type> <decl name> [type specific parms]\n" );
		return;
	}

	// look it up, skipping the public path so it won't parse or reference
	idDeclLocal* decl = FindTypeWithoutParsing( type, args.Argv( 1 ), false );
	if( !decl )
	{
		common->Printf( "%s '%s' not found.\n", declTypes[ type ]->typeName.c_str(), args.Argv( 1 ) );
		return;
	}

	// print information common to all decls
	common->Printf( "%s %s:\n", declTypes[ type ]->typeName.c_str(), decl->name.c_str() );
	common->Printf( "source: %s:%i\n", decl->sourceFile->fileName.c_str(), decl->sourceLine );
	common->Printf( "----------\n" );
	if( decl->textSource != NULL )
	{
		char* declText = ( char* )_alloca( decl->textLength + 1 );
		decl->GetText( declText );
		common->Printf( "%s\n", declText );
	}
	else
	{
		common->Printf( "NO SOURCE\n" );
	}
	common->Printf( "----------\n" );
	switch( decl->declState )
	{
		case DS_UNPARSED:
			common->Printf( "Unparsed.\n" );
			break;
		case DS_DEFAULTED:
			common->Printf( "<DEFAULTED>\n" );
			break;
		case DS_PARSED:
			common->Printf( "Parsed.\n" );
			break;
	}

	if( decl->referencedThisLevel )
	{
		common->Printf( "Currently referenced this level.\n" );
	}
	else if( decl->everReferenced )
	{
		common->Printf( "Referenced in a previous level.\n" );
	}
	else
	{
		common->Printf( "Never referenced.\n" );
	}

	// allow type-specific data to be printed
	if( decl->self != NULL )
	{
		decl->self->Print();
	}
}

/*
===================
idDeclManagerLocal::CreateNewDecl
===================
*/
idDecl* idDeclManagerLocal::CreateNewDecl( declType_t type, const char* name, const char* _fileName )
{
	int typeIndex = ( int )type;
	int i, hash;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL || typeIndex >= DECL_MAX_TYPES )
	{
		common->FatalError( "idDeclManager::CreateNewDecl: bad type: %i", typeIndex );
		return NULL;
	}

	char  canonicalName[MAX_STRING_CHARS];

	MakeNameCanonical( name, canonicalName, sizeof( canonicalName ) );

	idStr fileName = _fileName;
	fileName.BackSlashesToSlashes();

	// see if it already exists
	hash = hashTables[typeIndex].GenerateKey( canonicalName, false );
	for( i = hashTables[typeIndex].First( hash ); i >= 0; i = hashTables[typeIndex].Next( i ) )
	{
		if( linearLists[typeIndex][i]->name.Icmp( canonicalName ) == 0 )
		{
			linearLists[typeIndex][i]->AllocateSelf();
			return linearLists[typeIndex][i]->self;
		}
	}

	idDeclFile* sourceFile;

	// find existing source file or create a new one
	for( i = 0; i < loadedFiles.Num(); i++ )
	{
		if( loadedFiles[i]->fileName.Icmp( fileName ) == 0 )
		{
			break;
		}
	}
	if( i < loadedFiles.Num() )
	{
		sourceFile = loadedFiles[i];
	}
	else
	{
		sourceFile = new( TAG_DECL ) idDeclFile( fileName, type );
		sourceFile->layer = fileSystem->GetWriteLayer();	//puncho - MP-A5 (K23): a new file is written to gameFolder
		loadedFiles.Append( sourceFile );
	}

	idDeclLocal* decl = new( TAG_DECL ) idDeclLocal;
	decl->name = canonicalName;
	decl->type = type;
	decl->declState = DS_UNPARSED;
	decl->definedLayer = sourceFile->layer;	//puncho - MP-A5 (K44)
	decl->AllocateSelf();
	idStr header = declTypes[typeIndex]->typeName;
	idStr defaultText = decl->self->DefaultDefinition();


	int size = header.Length() + 1 + idStr::Length( canonicalName ) + 1 + defaultText.Length();
	char* declText = ( char* ) _alloca( size + 1 );

	memcpy( declText, header, header.Length() );
	declText[header.Length()] = ' ';
	memcpy( declText + header.Length() + 1, canonicalName, idStr::Length( canonicalName ) );
	declText[header.Length() + 1 + idStr::Length( canonicalName )] = ' ';
	memcpy( declText + header.Length() + 1 + idStr::Length( canonicalName ) + 1, defaultText, defaultText.Length() + 1 );

	decl->SetTextLocal( declText, size );
	decl->sourceFile = sourceFile;
	decl->sourceTextOffset = sourceFile->fileSize;
	decl->sourceTextLength = 0;
	decl->sourceLine = sourceFile->numLines;

	decl->ParseLocal();

	// add this decl to the source file list
	decl->nextInFile = sourceFile->decls;
	sourceFile->decls = decl;

	// add it to the hash table and linear list
	decl->index = linearLists[typeIndex].Num();
	hashTables[typeIndex].Add( hash, linearLists[typeIndex].Append( decl ) );

	return decl->self;
}

/*
===============
idDeclManagerLocal::RenameDecl
===============
*/
bool idDeclManagerLocal::RenameDecl( declType_t type, const char* oldName, const char* newName )
{

	char canonicalOldName[MAX_STRING_CHARS];
	MakeNameCanonical( oldName, canonicalOldName, sizeof( canonicalOldName ) );

	char canonicalNewName[MAX_STRING_CHARS];
	MakeNameCanonical( newName, canonicalNewName, sizeof( canonicalNewName ) );

	idDeclLocal*	decl = NULL;

	// make sure it already exists
	int typeIndex = ( int )type;
	int i, hash;
	hash = hashTables[typeIndex].GenerateKey( canonicalOldName, false );
	for( i = hashTables[typeIndex].First( hash ); i >= 0; i = hashTables[typeIndex].Next( i ) )
	{
		if( linearLists[typeIndex][i]->name.Icmp( canonicalOldName ) == 0 )
		{
			decl = linearLists[typeIndex][i];
			break;
		}
	}
	if( !decl )
	{
		return false;
	}

	//if ( !hashTables[(int)type].Get( canonicalOldName, &declPtr ) )
	//	return false;

	//decl = *declPtr;

	//Change the name
	decl->name = canonicalNewName;


	// add it to the hash table
	//hashTables[(int)decl->type].Set( decl->name, decl );
	int newhash = hashTables[typeIndex].GenerateKey( canonicalNewName, false );
	hashTables[typeIndex].Add( newhash, decl->index );

	//Remove the old hash item
	hashTables[typeIndex].Remove( hash, decl->index );

	return true;
}

/*
===================
idDeclManagerLocal::MediaPrint

This is just used to nicely indent media caching prints
===================
*/
void idDeclManagerLocal::MediaPrint( const char* fmt, ... )
{
	if( !decl_show.GetInteger() )
	{
		return;
	}
	for( int i = 0 ; i < indent ; i++ )
	{
		common->Printf( "    " );
	}
	va_list		argptr;
	char		buffer[1024];
	va_start( argptr, fmt );
	idStr::vsnPrintf( buffer, sizeof( buffer ), fmt, argptr );
	va_end( argptr );
	buffer[sizeof( buffer ) - 1] = '\0';

	common->Printf( "%s", buffer );
}

/*
===================
idDeclManagerLocal::WritePrecacheCommands
===================
*/
void idDeclManagerLocal::WritePrecacheCommands( idFile* f )
{
	for( int i = 0; i < declTypes.Num(); i++ )
	{
		int num;

		if( declTypes[i] == NULL )
		{
			continue;
		}

		num = linearLists[i].Num();

		for( int j = 0 ; j < num ; j++ )
		{
			idDeclLocal* decl = linearLists[i][j];

			if( !decl->referencedThisLevel )
			{
				continue;
			}

			char	str[1024];
			idStr::snPrintf( str, sizeof( str ), "touch %s %s\n", declTypes[i]->typeName.c_str(), decl->GetName() );
			common->Printf( "%s", str );
			f->Printf( "%s", str );
		}
	}
}

/********************************************************************/

const idMaterial* idDeclManagerLocal::FindMaterial( const char* name, bool makeDefault )
{
	return static_cast<const idMaterial*>( FindType( DECL_MATERIAL, name, makeDefault ) );
}

const idMaterial* idDeclManagerLocal::MaterialByIndex( int index, bool forceParse )
{
	return static_cast<const idMaterial*>( DeclByIndex( DECL_MATERIAL, index, forceParse ) );
}

/********************************************************************/

const idDeclSkin* idDeclManagerLocal::FindSkin( const char* name, bool makeDefault )
{
	return static_cast<const idDeclSkin*>( FindType( DECL_SKIN, name, makeDefault ) );
}

const idDeclSkin* idDeclManagerLocal::SkinByIndex( int index, bool forceParse )
{
	return static_cast<const idDeclSkin*>( DeclByIndex( DECL_SKIN, index, forceParse ) );
}

#if !defined( DMAP )

/********************************************************************/

const idSoundShader* idDeclManagerLocal::FindSound( const char* name, bool makeDefault )
{
	return static_cast<const idSoundShader*>( FindType( DECL_SOUND, name, makeDefault ) );
}

const idSoundShader* idDeclManagerLocal::SoundByIndex( int index, bool forceParse )
{
	return static_cast<const idSoundShader*>( DeclByIndex( DECL_SOUND, index, forceParse ) );
}

const idDeclElement* idDeclManagerLocal::FindElement( const char* name, bool makeDefault )
{
	return static_cast<const idDeclElement*>( FindType( DECL_ELEMENT, name, makeDefault ) );
}

const idDeclReaction* idDeclManagerLocal::FindReaction( const char* name, bool makeDefault )
{
	return static_cast<const idDeclReaction*>( FindType( DECL_REACTION, name, makeDefault ) );
}

#endif

/*
===================
idDeclManagerLocal::Touch
===================
*/
void idDeclManagerLocal::Touch( const idDecl* decl )
{

	if( decl->base->GetState() ==  DS_UNPARSED )
	{
		// This should parse the decl as well.
		FindType( decl->GetType(), decl->GetName() );
	}
}

/*
===================
idDeclManagerLocal::MakeNameCanonical
===================
*/
void idDeclManagerLocal::MakeNameCanonical( const char* name, char* result, int maxLength )
{
	int i, lastDot;

	lastDot = -1;
	for( i = 0; i < maxLength - 1 && name[i] != '\0'; i++ )
	{
		int c = name[i];
		if( c == '\\' )
		{
			result[i] = '/';
		}
		else if( c == '.' )
		{
			lastDot = i;
			result[i] = c;
		}
		else
		{
			result[i] = idStr::ToLower( c );
		}
	}
	if( lastDot != -1 )
	{
		result[lastDot] = '\0';
	}
	else
	{
		result[i] = '\0';
	}
}

/*
================
idDeclManagerLocal::ListDecls_f
================
*/
void idDeclManagerLocal::ListDecls_f( const idCmdArgs& args )
{
	int		i, j;
	int		totalDecls = 0;
	int		totalText = 0;
	int		totalStructs = 0;

	for( i = 0; i < declManagerLocal.declTypes.Num(); i++ )
	{
		int size, num;

		if( declManagerLocal.declTypes[i] == NULL )
		{
			continue;
		}

		num = declManagerLocal.linearLists[i].Num();
		totalDecls += num;

		size = 0;
		for( j = 0; j < num; j++ )
		{
			size += declManagerLocal.linearLists[i][j]->Size();
			if( declManagerLocal.linearLists[i][j]->self != NULL )
			{
				size += declManagerLocal.linearLists[i][j]->self->Size();
			}
		}
		totalStructs += size;

		common->Printf( "%4ik %4i %s\n", size >> 10, num, declManagerLocal.declTypes[i]->typeName.c_str() );
	}

	for( i = 0 ; i < declManagerLocal.loadedFiles.Num() ; i++ )
	{
		idDeclFile*	df = declManagerLocal.loadedFiles[i];
		totalText += df->fileSize;
	}

	common->Printf( "%i total decls is %i decl files\n", totalDecls, declManagerLocal.loadedFiles.Num() );
	common->Printf( "%iKB in text, %iKB in structures\n", totalText >> 10, totalStructs >> 10 );
}

//puncho start - MP-A5 (K22, K23, K44)
/*
===================
idDeclManagerLocal::AddConflict

One entry per decl and losing file, so a file parsed again replaces its entry instead of appending a second one
===================
*/
void idDeclManagerLocal::AddConflict( const idDeclLocal* decl, const char* loserFile, int loserLine, int loserLayer )
{
	for( int i = 0; i < conflicts.Num(); i++ )
	{
		if( conflicts[i].type == decl->type && conflicts[i].index == decl->index && conflicts[i].loserFile.Icmp( loserFile ) == 0 )
		{
			conflicts.RemoveIndex( i );
			break;
		}
	}
	declConflict_t& conflict = conflicts.Alloc();
	conflict.type = decl->type;
	conflict.index = decl->index;
	conflict.loserFile = loserFile;
	conflict.loserLine = loserLine;
	conflict.loserLayer = loserLayer;
}

/*
===================
idDeclManagerLocal::RemoveConflicts

A file about to be parsed again finds its losing definitions again
===================
*/
void idDeclManagerLocal::RemoveConflicts( const char* loserFile )
{
	for( int i = conflicts.Num() - 1; i >= 0; i-- )
	{
		if( conflicts[i].loserFile.Icmp( loserFile ) == 0 )
		{
			conflicts.RemoveIndex( i );
		}
	}
}

/*
===================
idDeclManagerLocal::PrintConflicts

The decl conflict report: every decl defined in more than one file, the winner first. A higher layer takes a decl over
and keeps its index (K22); inside one layer the first definition wins. listModConflicts is the per-file view and prints
the layers' limits (K24).
===================
*/
void idDeclManagerLocal::PrintConflicts() const
{
	common->Printf( "%d decl conflicts (a decl defined in more than one file; the first file named wins):\n", conflicts.Num() );
	for( int i = 0; i < conflicts.Num(); i++ )
	{
		const declConflict_t& conflict = conflicts[i];
		const idDeclLocal* decl = linearLists[conflict.type][conflict.index];
		const int winnerLayer = decl->sourceFile->layer;
		common->Printf( "  %s '%s': %s %s:%d over %s %s:%d\n", declTypes[conflict.type]->typeName.c_str(), decl->name.c_str(),
						( winnerLayer >= 0 ) ? fileSystem->GetLayerName( winnerLayer ) : "implicit", decl->sourceFile->fileName.c_str(), decl->sourceLine,
						( conflict.loserLayer >= 0 ) ? fileSystem->GetLayerName( conflict.loserLayer ) : "implicit", conflict.loserFile.c_str(), conflict.loserLine );
	}
}

/*
===================
idDeclManagerLocal::ListDeclConflicts_f
===================
*/
void idDeclManagerLocal::ListDeclConflicts_f( const idCmdArgs& args )
{
	declManagerLocal.PrintConflicts();
}

/*
===================
idDeclManagerLocal::FinishDeclRegistration

The save header (K44), computed once the game has registered its folders, over explicit entityDefs only: per layer,
the count and a CRC of the entityDef names that layer first defines, in index order, beside the mod list. An override
defines nothing new and a text edit names nothing new, so both keep a save loading; a new or removed entityDef shifts
the indices that saves store raw (entityDefNumber, lastDamageDef), so it changes the header and the save is refused by
name. No other decl type's index reaches a save (P1-M1), so a new material, sound or skin keeps every save loading.
===================
*/
void idDeclManagerLocal::FinishDeclRegistration()
{
	const int numLayers = fileSystem->GetNumLayers();

	layerModList.Clear();
	layerDigests.Clear();
	idStrList mods;
	fileSystem->GetModList( mods );
	for( int i = 0; i < mods.Num(); i++ )
	{
		layerModList += ( i > 0 ) ? "," : "";
		layerModList += mods[i];
	}

	const declType_t type = DECL_ENTITYDEF;	//puncho - P1-M1: the one type whose indices saves store raw
	int counts[ MAX_MOD_LAYERS + 1 ];
	unsigned int crcs[ MAX_MOD_LAYERS + 1 ];
	for( int layer = 0; layer < numLayers; layer++ )
	{
		counts[layer] = 0;
		CRC32_InitChecksum( crcs[layer] );
	}
	for( int i = 0; i < linearLists[type].Num(); i++ )
	{
		const idDeclLocal* decl = linearLists[type][i];
		if( decl->sourceFile == &implicitDecls || decl->definedLayer < 0 || decl->definedLayer >= numLayers )
		{
			continue;
		}
		counts[decl->definedLayer]++;
		CRC32_UpdateChecksum( crcs[decl->definedLayer], decl->name.c_str(), decl->name.Length() + 1 );
	}
	for( int layer = 0; layer < numLayers; layer++ )
	{
		if( counts[layer] > 0 )
		{
			layerDeclDigest_t& digest = layerDigests.Alloc();
			digest.layer = layer;
			digest.type = type;
			digest.count = counts[layer];
			digest.crc = crcs[layer];
			CRC32_FinishChecksum( digest.crc );
		}
	}

	if( conflicts.Num() > 0 )
	{
		PrintConflicts();
	}
}

/*
===================
idDeclManagerLocal::GetLayerSaveHeader
===================
*/
void idDeclManagerLocal::GetLayerSaveHeader( idDict& header ) const
{
	header.Set( "modList", layerModList );
	for( int i = 0; i < layerDigests.Num(); i++ )
	{
		const layerDeclDigest_t& digest = layerDigests[i];
		header.Set( va( "layerDecls_%d_%s", digest.layer, declTypes[digest.type]->typeName.c_str() ), va( "%d %08x", digest.count, digest.crc ) );
	}
}
//puncho end

/*
===================
idDeclManagerLocal::ReloadDecls_f

Reload will not find any new files created in the directories, it
will only reload existing files.

A reload will never cause anything to be purged.
===================
*/
void idDeclManagerLocal::ReloadDecls_f( const idCmdArgs& args )
{
	bool	force;

	if( !idStr::Icmp( args.Argv( 1 ), "all" ) )
	{
		force = true;
		common->Printf( "reloading all decl files:\n" );
	}
	else
	{
		force = false;
		common->Printf( "reloading changed decl files:\n" );
	}

	declManagerLocal.Reload( force );
}

/*
===================
idDeclManagerLocal::TouchDecl_f
===================
*/
void idDeclManagerLocal::TouchDecl_f( const idCmdArgs& args )
{
	int	i;

	if( args.Argc() != 3 )
	{
		common->Printf( "usage: touch <type> <name>\n" );
		common->Printf( "valid types: " );
		for( int i = 0 ; i < declManagerLocal.declTypes.Num() ; i++ )
		{
			if( declManagerLocal.declTypes[i] )
			{
				common->Printf( "%s ", declManagerLocal.declTypes[i]->typeName.c_str() );
			}
		}
		common->Printf( "\n" );
		return;
	}

	for( i = 0; i < declManagerLocal.declTypes.Num(); i++ )
	{
		if( declManagerLocal.declTypes[i] && declManagerLocal.declTypes[i]->typeName.Icmp( args.Argv( 1 ) ) == 0 )
		{
			break;
		}
	}
	if( i >= declManagerLocal.declTypes.Num() )
	{
		common->Printf( "unknown decl type '%s'\n", args.Argv( 1 ) );
		return;
	}

	const idDecl* decl = declManagerLocal.FindType( ( declType_t )i, args.Argv( 2 ), false );
	if( !decl )
	{
		common->Printf( "%s '%s' not found\n", declManagerLocal.declTypes[i]->typeName.c_str(), args.Argv( 2 ) );
	}
}

// RB begin
#if !defined( DMAP )

void idDeclManagerLocal::ExportEntityDefsToBlender_f( const idCmdArgs& args )
{
	idStr jsonStringsFileName = "_bl/entities.json";
	idFileLocal file( fileSystem->OpenFileWrite( jsonStringsFileName, "fs_basepath" ) );

	if( file == NULL )
	{
		idLib::Printf( "Failed to entity declarations data to JSON.\n" );
	}

	int totalEntitiesCount = 0;
	int totalModelsCount = 0;

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	file->Printf( "{\n\t\"entities\": {" );

	int count = declManagerLocal.linearLists[ DECL_ENTITYDEF ].Num();
	for( int i = 0; i < count; i++ )
	{
		const idDeclEntityDef* decl = static_cast< const idDeclEntityDef* >( declManagerLocal.FindType( DECL_ENTITYDEF, declManagerLocal.linearLists[ DECL_ENTITYDEF ][ i ]->GetName(), false ) );

		totalEntitiesCount++;

		file->Printf( "\n\t\t\"%s\": {\n", decl->GetName() );
		decl->dict.WriteJSON( file, "\t\t" );

		if( i == ( count - 1 ) )
		{
			file->Printf( "\t\t}\n" );
		}
		else
		{
			file->Printf( "\t\t},\n" );
		}
	}

	file->Printf( "\t}\n" );
	file->Printf( "}\n" );

	file->Flush();

	com_editors &= ~EDITOR_EXPORTDEFS;

	idLib::Printf( "\nData written to %s\n", jsonStringsFileName.c_str() );
	idLib::Printf( "----------------------------\n" );
	idLib::Printf( "Wrote %d Entities.\n", totalEntitiesCount );
	idLib::Printf( "Wrote %d Models.\n", totalModelsCount );
}

void idDeclManagerLocal::ExportMaterialsToBlender_f( const idCmdArgs& args )
{
	idStr jsonStringsFileName = "_bl/materials.json";
	idFileLocal file( fileSystem->OpenFileWrite( jsonStringsFileName, "fs_basepath" ) );

	if( file == NULL )
	{
		idLib::Printf( "Failed to entity declarations data to JSON.\n" );
	}

	int totalMaterialsCount = 0;

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	file->Printf( "{\n\t\"materials\": {" );

	int count = declManagerLocal.linearLists[ DECL_MATERIAL ].Num();

	CommandlineProgressBar progressBar( count, renderSystem->GetWidth(), renderSystem->GetHeight() );
	progressBar.Start();

	for( int i = 0; i < count; i++ )
	{
		const idMaterial* material = static_cast< const idMaterial* >( declManagerLocal.FindType( DECL_MATERIAL, declManagerLocal.linearLists[ DECL_MATERIAL ][ i ]->GetName(), false ) );

#if 0
		const char* matName = material->GetName();
		if( idStr::FindText( matName, "textures/base_floor/ghotile3", false ) != -1 )
		{
			totalMaterialsCount++;
		}
#endif

		material->ExportJSON( file, i == ( count - 1 ) );

		totalMaterialsCount++;
		progressBar.Increment( true );
	}

	file->Printf( "\t}\n" );
	file->Printf( "}\n" );

	file->Flush();

	com_editors &= ~EDITOR_EXPORTDEFS;

	idLib::Printf( "\nData written to %s\n", jsonStringsFileName.c_str() );
	idLib::Printf( "----------------------------\n" );
	idLib::Printf( "Wrote %d Materials.\n", totalMaterialsCount );
}

class idSort_CompareEntityDefEntity : public idSort_Quick< const idDeclEntityDef*, idSort_CompareEntityDefEntity >
{
public:
	int Compare( const idDeclEntityDef* const& a, const idDeclEntityDef* const& b ) const
	{
		return idStr::Icmp( a->GetName(), b->GetName() );
	}
};

enum EVAR_TYPES
{
	EVAR_STRING,
	EVAR_INT,
	EVAR_FLOAT,
	EVAR_BOOL,
	EVAR_COLOR,
	EVAR_MATERIAL,
	EVAR_MODEL,
	EVAR_GUI,
	EVAR_SOUND
};

struct evarPrefix_t
{
	int type;
	const char* prefix;
};

static const evarPrefix_t EvarPrefixes[] =
{
	{ EVAR_STRING,  "editor_var " },
	{ EVAR_INT,		"editor_int " },
	{ EVAR_FLOAT,	"editor_float " },
	{ EVAR_BOOL,	"editor_bool " },
	{ EVAR_COLOR,	"editor_color " },
	{ EVAR_MATERIAL, "editor_material " },	// the light's texture and mat_demonic
	{ EVAR_MATERIAL, "editor_mat " },
	{ EVAR_MODEL,	"editor_model " },
	{ EVAR_GUI,		"editor_gui " },
	{ EVAR_SOUND,	"editor_snd "}
};

static const int NumEvarPrefixes = sizeof( EvarPrefixes ) / sizeof( evarPrefix_t );

struct LocalEvar_t
{
	int	type;
	idStr fullname;
	idStr name;
	idStr desc;
};

// Doom 3 links entities through "name" and "target", "target1" .. "targetN", but TrenchBroom only
// draws links between keys typed target_source and target_destination
static const char* const FGD_NAME_DESC		= "Entity name; other entities target this";
static const char* const FGD_TARGET_DESC	= "Entity to trigger; target1..targetN also link";
static const char* const FGD_LINK_DESC		= "Name of another entity";

// keys besides target and targetN whose value is the name of another entity
static const char* const FGD_LINK_KEYS[] =
{
	"cameraTarget",
	"guiTarget",
	"modelTarget",
	"triggerOpened",
	"triggerClosed",
	"triggerBlocked",
	"buddy",
	"camShot",
	"switchToView",
	"bind",
	"sealed_by"		//puncho - P2.4b review: the func_door that keeps a map graph doorway shut
};

static const int FGD_NUM_LINK_KEYS = sizeof( FGD_LINK_KEYS ) / sizeof( FGD_LINK_KEYS[ 0 ] );

// TrenchBroom has no boolean property type, so booleans become a No/Yes combo box
static const char* const FGD_BOOL_CHOICES	= " =\n\t[\n\t\t0 : \"No\"\n\t\t1 : \"Yes\"\n\t]\n";

// the names EM_ParseFromDict accepts, captioned as in the light editor; an unknown name falls back to
// invsquare_clamped and none
static const char* const FGD_FALLOFF_CHOICES	= " =\n\t[\n"
		"\t\t\"invsquare\" : \"Inverse square (unbounded)\"\n"
		"\t\t\"linear\" : \"Linear\"\n"
		"\t\t\"smooth\" : \"Smooth\"\n"
		"\t\t\"exponential\" : \"Exponential\"\n"
		"\t\t\"invsquare_clamped\" : \"Inverse square (clamped), PBR safe\"\n"
		"\t]\n";

static const char* const FGD_PATTERN_CHOICES	= " =\n\t[\n"
		"\t\t\"none\" : \"None\"\n"
		"\t\t\"subsurface\" : \"Subsurface (warm halo)\"\n"
		"\t\t\"ice\" : \"Ice (cool noise)\"\n"
		"\t\t\"caustic\" : \"Caustic (sharp noise)\"\n"
		"\t\t\"banded\" : \"Banded (sine rings)\"\n"
		"\t\t\"granular\" : \"Granular (stippled)\"\n"
		"\t\t\"optical\" : \"Optical (lens rings)\"\n"
		"\t]\n";

// TRACK J ( WP-J26 ): emit_texture's three values ( emitterTextureMode_t )
static const char* const FGD_EMIT_TEXTURE_CHOICES	= " =\n\t[\n"
		"\t\t0 : \"Its own colour\"\n"
		"\t\t1 : \"The texture's colour\"\n"
		"\t\t2 : \"The texture light's picture\"\n"
		"\t]\n";

//puncho start - emit_shape and emit_effect, the names EM_ParseFromDict accepts
static const char* const FGD_EMIT_SHAPE_CHOICES	= " =\n\t[\n"
		"\t\t\"omni\" : \"Omni\"\n"
		"\t\t\"spot\" : \"Spot\"\n"
		"\t\t\"sun\" : \"Sun\"\n"
		"\t]\n";

// captioned as predef_lightstylesinfo captions the styles
static const char* const FGD_EMIT_EFFECT_CHOICES	= " =\n\t[\n"
		"\t\t\"none\" : \"None\"\n"
		"\t\t\"flicker_a\" : \"Flicker A\"\n"
		"\t\t\"slow_strong_pulse\" : \"Slow Strong Pulse\"\n"
		"\t\t\"candle_a\" : \"Candle A\"\n"
		"\t\t\"fast_strobe\" : \"Fast Strobe\"\n"
		"\t\t\"gentle_pulse\" : \"Gentle Pulse\"\n"
		"\t\t\"flicker_b\" : \"Flicker B\"\n"
		"\t\t\"candle_b\" : \"Candle B\"\n"
		"\t\t\"candle_c\" : \"Candle C\"\n"
		"\t\t\"slow_strobe\" : \"Slow Strobe\"\n"
		"\t\t\"fluorescent\" : \"Fluorescent Flicker\"\n"
		"\t\t\"slow_pulse\" : \"Slow Pulse (no black)\"\n"
		"\t\t\"strobe\" : \"Strobe\"\n"
		"\t\t\"pulse\" : \"Pulse\"\n"
		"\t\t\"flicker\" : \"Flicker\"\n"
		"\t]\n";
//puncho end

// V7 ( row 51 ): the key volumetric ( renderLight_t::volumetricMode ), worded as the light editor's combo words it
static const char* const FGD_VOLUMETRIC_CHOICES	= " =\n\t[\n"
		"\t\t0 : \"Automatic\"\n"
		"\t\t1 : \"Always\"\n"
		"\t\t2 : \"Never\"\n"
		"\t]\n";

// WP-J27: the key bloom_shape ( renderBloomStyle_t::shape ), worded as the light editor's Bloom tab words it
static const char* const FGD_BLOOM_SHAPE_CHOICES	= " =\n\t[\n"
		"\t\t0 : \"As the view\"\n"
		"\t\t1 : \"Star\"\n"
		"\t\t2 : \"Glow\"\n"
		"\t]\n";

struct fgdLightKey_t
{
	const char*		key;
	const char*		type;			// FGD property type
	const char*		defaultValue;	// the engine's; NULL for the spot vectors, light_origin and light_angles, whose absence is the default
	const char*		desc;
	const char*		choices;		// the " = [ ... ]" block of a choices key, else NULL
};

// The light keys idGameEdit::ParseSpawnArgsToRenderLight and EM_ParseFromDict read, none of which the
// light entityDef declares, and emit_auto_range, which only the editors read.
static const fgdLightKey_t FGD_LIGHT_KEYS[] =
{
	{ "light_radius",			"string",	"300 300 300",			"Point light half extents x y z; without it the single light value is used. For an emitter its reach, each at least 1: an omni's or a sun's box, a spot's range three times",	NULL },
	{ "light_center",			"string",	"0 0 0",				"Light and shadow centre offset inside the volume; for a parallel light the direction to the light",	NULL },
	{ "light_target",			"string",	NULL,					"Spot frustum target in light space; with light_right and light_up it makes a spot light",	NULL },
	{ "light_right",			"string",	NULL,					"Spot frustum right vector in light space; needs light_target and light_up",			NULL },
	{ "light_up",				"string",	NULL,					"Spot frustum up vector in light space; needs light_target and light_right",			NULL },
	{ "light_start",			"string",	NULL,					"Optional spot near plane point in light space",										NULL },
	{ "light_end",				"string",	NULL,					"Optional spot far plane point in light space; defaults to light_target",				NULL },
	{ "light_origin",			"string",	NULL,					"Shine from this world point instead of the entity origin, for a light with a fixture model",	NULL },
	{ "light_angles",			"string",	NULL,					"Pitch yaw roll of such a light; rotation and light_rotation override it",				NULL },
	{ "parallel",				"choices",	"0",					"Sun light: parallel rays from the light_center direction",								FGD_BOOL_CHOICES },
	{ "primarySun",				"choices",	"0",					"Marks this parallel light as the map's sun for cascaded shadows and the forward light list",	FGD_BOOL_CHOICES },
	{ "forward",				"integer",	"0",					"Lighting path: 0 = automatic, 1 = force the forward light list, 2 = force the legacy interaction path",	NULL },
	{ "volumetric",				"choices",	"0",					"Froxel fog: Automatic = the fog takes the light where its shadow is known ( a shadow map with a place, or no shadow caster at all ), Always = also where it has no shadow map ( a light without shadows opts in; its fog shines through walls ), Never = the light adds no fog. A fog light: Automatic, or Never for the classic fog pass only",	FGD_VOLUMETRIC_CHOICES },
	{ "fog_albedo",				"float",	NULL,					"Froxel fog, a fog light only: the share of its fog that scatters the lights and the ambient, 0 to 1 ( 0 = it scatters nothing, as the fog pass draws it; its glow is fog_emission ). Without the key the fog light takes the default for fog lights, r_volumetricFogLightAlbedo",	NULL },	// TRACK J ( WP-J23 ): no default value: the cvar's
	{ "fog_emission",			"float",	"1",					"Froxel fog, a fog light only: how strongly its fog glows with the light's colour, 0 to 8 ( 1 = as the fog pass draws it; 0 = it only darkens and scatters )",	NULL },
	{ "fog_edge",				"float",	"0",					"Froxel fog, a fog light only: soft sides: over this many units inside its volume's faces the fog thins to nothing, all but the fog plane's face ( an unrotated box's top, a projected light's far face ), which keeps its ramp, 0 to 4,096 ( 0 = hard sides )",	NULL },
	{ "mediaShadows",			"choices",	"0",					"Cast volumetric media shadow from froxel fog/smoke onto surfaces and fog",				FGD_BOOL_CHOICES },
	{ "emit_glow",				"choices",	"1",					"Glow ( WP-J21 ): 0 = this light's fog and its visual model give no bloom glow",		FGD_BOOL_CHOICES },
	{ "caustics",				"float",	"0",					"Analytical water caustics ( WP-J16 ): > 0 forces this shadowed light to project analytical caustics onto diffuse surfaces even without a caustics water surface (amplitude multiplier 0..3.98)",	NULL },
	{ "emit_caustics",			"choices",	"1",					"Analytical water caustics ( WP-J16 ): 0 = this light never projects water caustics even when intersecting a caustics surface",	FGD_BOOL_CHOICES },
	// WP-J27: the light's own bloom ( idLight::ParseBloomStyle ), on its visual model and on its modelTarget fixture. A shape
	// reads only its own keys; the editor keeps the other shape's keys on the light
	{ "bloom_shape",			"choices",	"0",					"Bloom shape ( WP-J27 ): As the view = the System Options bloom shape and values; Star = diffraction spikes with this light's bloom_spike keys; Glow = the unpointed inverse-square glow with this light's bloom_glow_radius and bloom_glare. Needs Fourier Bloom on in System Options; any other value is As the view",	FGD_BLOOM_SHAPE_CHOICES },
	{ "bloom_intensity",		"float",	"1",					"Bloom strength of this light, every shape: its light enters the bloom this many times, 0 to 4 ( 1 = as the view's ). Needs Bloom From set to Emitters and Fog",	NULL },
	{ "bloom_hot_boost",		"float",	NULL,					"Bloom hot boost in stops, 0 to 8, every shape: brightens this light's hottest pixels for the Fourier bloom only, so its star or glow carries further. Without the key the light takes the view's hot boost; 0 is this light's own 0",	NULL },
	{ "bloom_spikes",			"integer",	"3",					"Star: the arms through the lamp, 1 to 7; n arms are 2n points ( 3 = six points )",	NULL },
	{ "bloom_spike_rotation",	"float",	"0.5",					"Star: turns the star, 0 to 1; 0 and 1 are the same",									NULL },
	{ "bloom_spike_radius",		"float",	"0",					"Star: the arms' length, 0 to 1 ( 0 short and tight to the light, 1 the whole reach )",	NULL },
	{ "bloom_spike_blur",		"float",	"0",					"Star: the arms' width, softening their edges, 0 to 1",									NULL },
	{ "bloom_spike_spread",		"float",	"0",					"Star: fans each arm out along its length, 0 to 1 ( 0 = thin lines )",					NULL },
	{ "bloom_spike_ratio",		"float",	"0",					"Star: stretches the star across ( above 0 ) or up and down ( below 0 ), -1 to 1",		NULL },
	{ "bloom_spike_ringing",	"float",	"0.75",					"Star: the bright and dark bands along each arm, 0 to 1",								NULL },
	{ "bloom_spike_shift",		"float",	"0.1",					"Star: spectral shift, a rainbow along the arms, 0 to 1",								NULL },
	{ "bloom_spike_falloff",	"float",	"0",					"Star: the fall along the arms, 0 to 1 ( 0 = the plan's short fall; more carries the light further along the arms )",	NULL },
	{ "bloom_glow_radius",		"float",	"1",					"Glow: how far the glow spreads round the light, a share of the reach, 0 to 1",			NULL },
	{ "bloom_glare",			"float",	"0",					"Glow: a tight bright core within the glow, 0 to 1",									NULL },
	// TRACK J ( WP-J10 ): the lamp's size and the shadow's softness ( Light.cpp ParseLightShapeKeys )
	{ "lamp_radius",			"float",	"0",					"Lamp radius in units, 0 to 256 ( 0 = a point, as before ): widens the highlight, and unless shadow_softness is set softens the shadow by the lamp's width where the light falls. Keep it below the distance to the nearest surface: a surface inside the radius takes a broad sheen ( never sharper than a point; past a few units of radius only the highlight keeps widening, the shadow's softness having run out as shadow_softness's does ). A lamp costs a little GPU time where the light is drawn per light ( about a sixth of that pass with every light a lamp ). Not on a sun ( see sun_angle ), an ambient, fog or blend light",	NULL },
	{ "shadow_softness",		"float",	NULL,					"Shadow softness, 0.4 to 4 ( 1 = the usual edge, 2 = twice the edge the light has at that distance ). Without the key the softness follows lamp_radius ( on a sun, sun_angle ), or is 1 when that is 0. Above 1 the light's shadow map is drawn smaller, so thin casters lose detail; on a local light the softness runs out with distance ( up to 4 times near the light, 2 times at a middle distance, none far away ), on a sun every cascade is drawn smaller alike. Not on an ambient, fog or blend light",	NULL },
	{ "sun_angle",				"float",	"0",					"A sun only: the sun's angular diameter in degrees, 0 to 30 ( 0 = a point, as before; the real sun is about 0.53 ). Widens the sun's highlight ( at 0.53 visible only on near-mirror surfaces ) and, unless shadow_softness is set, softens its shadow ( about twice at 1.5 degrees, 4 times, the most, from about 3; above that only the highlight widens; the real sun's 0.53 leaves the shadow as it is )",	NULL },
	// TRACK J ( WP-J29 ): light sets ( Light.cpp LightBounceSetKey )
	{ "bounce_set",				"string",	NULL,					"The light's bounce in the baked light grid, for lights that change: 0 = baked in with the still lights, 1 = baked apart and added back at its strength of the moment ( it fades, flickers or goes out with the light ), any other word = baked apart with every light that has the same word ( a bank one switch turns off ). Without the key a light that flickers, pulses with a sound, starts off, can be broken or is the target of another entity is baked apart by itself, lamps that flicker alike together; a light bound to a moving or rotating entity, or one under 96 units of radius or 0.1 of effective colour, stays baked in (hanging swinglights and static-bound fixtures stay dynamic). Takes effect at the next light-grid bake",	NULL },
	// TRACK J ( J-d editor ): a sun aimed by angle
	{ "sun_azimuth",			"float",	NULL,					"A parallel light ( a sun ) only: the compass direction to the sun in degrees, turning from +X ( 0 ) towards +Y ( 90 ), as a yaw; -X is 180 and -Y is 270. With sun_elevation it gives the direction to the sun and wins over light_center. If only sun_elevation is set the azimuth is 0. Leave both keys off to aim the sun with light_center. Ignored on a light that is not parallel",	NULL },
	{ "sun_elevation",			"float",	NULL,					"A parallel light ( a sun ) only: the height of the sun above the horizon in degrees, -90 to 90: 0 = on the horizon in the sun_azimuth direction, 90 = straight overhead ( +Z ), below 0 = shining up from beneath. With sun_azimuth it gives the direction to the sun and wins over light_center. If only sun_azimuth is set the elevation is 45. Ignored on a light that is not parallel",	NULL },
	{ "noshadows",				"choices",	"0",					"The light casts no shadows",															FGD_BOOL_CHOICES },
	{ "nospecular",				"choices",	"0",					"The light adds no specular highlights, diffuse only",									FGD_BOOL_CHOICES },
	//puncho start - the emitter block ( G0 section 2 ); EM_ParseAllFromDict reads each of these keys
	{ "emitter",				"choices",	"0",					"Shade from the lamp with a falloff curve instead of the light textures; texture, style and the spot vectors are then ignored, except as emit_texture says",	FGD_BOOL_CHOICES },
	{ "emit_shape",				"choices",	NULL,					"Emitter shape; without it a sun when parallel is 1, else an omni. A spot points along its rotation",	FGD_EMIT_SHAPE_CHOICES },
	{ "emit_auto_range",		"choices",	"1",					"Editors only: the range follows intensity, size, start and falloff",					FGD_BOOL_CHOICES },
	{ "emit_falloff",			"choices",	"invsquare_clamped",	"Emitter falloff curve from the bulb out to the range; a sun has none",					FGD_FALLOFF_CHOICES },
	{ "emit_size",				"float",	"96",					"World units, at least 1: the distance over which the curve falls",						NULL },
	{ "emit_start",				"float",	"0",					"World units, at least 0: full strength up to this distance from the bulb; at most the range minus 1",	NULL },
	{ "emit_clamp",				"choices",	"1",					"Clamp the falloff to 0..1 like a light texture; off lets it reach 64 near the bulb",	FGD_BOOL_CHOICES },
	{ "emit_cone",				"string",	"60",					"Spot only: full cone angle in degrees, 1 to 120; two numbers h v for an elliptical beam",	NULL },
	{ "emit_penumbra",			"float",	"0.2",					"Spot only: soft edge width of the beam, 0 to 1",										NULL },
	{ "emit_square",			"float",	"2",					"Spot only: beam shape exponent 1.5 to 32; 2 is an ellipse, 16 nearly a rectangle",		NULL },
	{ "emit_pattern",			"choices",	"none",					"Pattern that modulates the falloff",													FGD_PATTERN_CHOICES },
	{ "emit_pattern_strength",	"float",	"0",					"Pattern strength, 0 to 1",																NULL },
	{ "emit_pattern_scale",		"float",	"1",					"Pattern scale in world units round the bulb; larger is finer, 1 the size a light of radius 256 shows",	NULL },
	{ "emit_pattern_phase",		"float",	"0",					"Pattern phase; shifts the pattern",														NULL },
	{ "emit_effect",			"choices",	"none",					"Brightness effect: a predefined light style or a waveform",							FGD_EMIT_EFFECT_CHOICES },
	{ "emit_effect_speed",		"float",	"1",					"Effect speed, 0 to 100",																NULL },
	{ "emit_effect_amount",		"float",	"1",					"Effect amount, 0 to 1; 0 is a steady light",											NULL },
	{ "emit_effect_phase",		"float",	"0",					"Effect phase, used modulo 1",															NULL },
	// TRACK J ( WP-J26 )
	{ "emit_texture",			"choices",	"0",					"What the emitter takes from its texture: 0 = nothing ( its own colour ), 1 = the texture's colour ( flicker tables, sound, a broken stage, setShader ) through the falloff curve, 2 = drawn exactly as the texture light it is ( picture, frustum, turning matrix ): then the spot vectors, light_center and parallel are read and the curve, shape and pattern keys are not. A fog, blend or ambient texture is refused. Ignored without emitter 1",	FGD_EMIT_TEXTURE_CHOICES }
	//puncho end
};

static const int FGD_NUM_LIGHT_KEYS = sizeof( FGD_LIGHT_KEYS ) / sizeof( FGD_LIGHT_KEYS[ 0 ] );

//puncho - P2b.2.4: the FGD property type of a schema row, by schemaKeyType_t (Game.h); a keyed row is never SCHEMA_KEY_NONE
static const char* const FGD_SCHEMA_TYPES[] = { NULL, "integer", "float", "choices", "string" };
compile_time_assert( sizeof( FGD_SCHEMA_TYPES ) / sizeof( FGD_SCHEMA_TYPES[ 0 ] ) == SCHEMA_KEY_STRING + 1 );

// every inherit walk stops here, so a cyclic chain cannot hang the export
static const int FGD_MAX_INHERIT_DEPTH = 32;

/*
================
FGD_CleanString

FGD strings have no escape sequences: a '"' inside a value ends the string early. A '\' becomes '/'
so that no reader that does treat it as an escape can swallow the closing '"'.
================
*/
static idStr FGD_CleanString( const char* text )
{
	idStr clean = text;
	clean.ReplaceChar( '"', '\'' );
	clean.ReplaceChar( '\\', '/' );
	return clean;
}

/*
================
FGD_IsNumber

idStr::IsNumeric also accepts "", "-" and ".", which TrenchBroom reads as a broken number or a word
================
*/
static bool FGD_IsNumber( const char* text )
{
	if( !idStr::IsNumeric( text ) )
	{
		return false;
	}

	for( ; *text != '\0'; text++ )
	{
		if( idStr::CharIsNumeric( *text ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
FGD_LinkType

The FGD type of a key whose value names an entity, or NULL: "name" is what other entities point at
(target_source); "target", "target1" .. "targetN" and FGD_LINK_KEYS point at it (target_destination)
================
*/
static const char* FGD_LinkType( const char* key )
{
	if( idStr::Cmp( key, "name" ) == 0 )
	{
		return "target_source";
	}

	// "target" followed by digits only
	const int targetLen = 6;
	if( idStr::Cmpn( key, "target", targetLen ) == 0 )
	{
		const char* c = key + targetLen;
		while( idStr::CharIsNumeric( *c ) )
		{
			c++;
		}

		if( *c == '\0' )
		{
			return "target_destination";
		}
	}

	for( int i = 0; i < FGD_NUM_LINK_KEYS; i++ )
	{
		if( idStr::Icmp( key, FGD_LINK_KEYS[ i ] ) == 0 )
		{
			return "target_destination";
		}
	}

	return NULL;
}

/*
================
FGD_WriteLinkProperties

Every class but worldspawn can be named and can target others; writes whichever of the two link
properties the class has not declared itself
================
*/
static void FGD_WriteLinkProperties( idFile* file, const bool wroteName, const bool wroteTarget )
{
	if( !wroteName )
	{
		file->Printf( "\tname(target_source) : \"%s\"\n", FGD_NAME_DESC );
	}

	if( !wroteTarget )
	{
		file->Printf( "\ttarget(target_destination) : \"%s\"\n", FGD_TARGET_DESC );
	}
}

/*
================
FGD_FindParent

The entityDef decl inherits from, or NULL when it inherits nothing or names an entityDef that does
not exist. EDITOR_EXPORTDEFS leaves the "inherit" key in the dict. FindType without makeDefault
creates no decl, but a name that another lookup created implicitly comes back defaulted.
================
*/
static const idDeclEntityDef* FGD_FindParent( const idDeclEntityDef* decl )
{
	const idKeyValue* kv = decl->dict.MatchPrefix( "inherit", NULL );
	if( kv == NULL )
	{
		return NULL;
	}

	const idDeclEntityDef* parent = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, kv->GetValue(), false ) );
	if( parent == NULL || parent->GetState() == DS_DEFAULTED || parent->IsImplicit() )
	{
		return NULL;
	}

	return parent;
}

//puncho start - P2b.2.4: the schema keys (K9)
/*
================
FGD_FindInheritedKey

The key's pair in decl or, failing that, in its nearest ancestor that sets it: the value the merged def holds at run
time, which EDITOR_EXPORTDEFS leaves unmerged. Keys compare as idDict::FindKey does, case-insensitively.
================
*/
static const idKeyValue* FGD_FindInheritedKey( const idDeclEntityDef* decl, const char* key )
{
	for( int depth = 0; decl != NULL && depth < FGD_MAX_INHERIT_DEPTH; depth++ )
	{
		const idKeyValue* kv = decl->dict.FindKey( key );
		if( kv != NULL )
		{
			return kv;
		}

		decl = FGD_FindParent( decl );
	}
	return NULL;
}

/*
================
FGD_IsSameDefault

Two schema rows have the same DEFAULT: both NODEF (NULL), or the same text
================
*/
static bool FGD_IsSameDefault( const char* a, const char* b )
{
	if( a == NULL || b == NULL )
	{
		return ( a == b );
	}
	return ( idStr::Cmp( a, b ) == 0 );
}

// one key of K( decl ): the row that stands for it and, for the drift's override line, whether its rows disagree
struct fgdSchemaKey_t
{
	const schemaKey_t*	row;			// the most derived row of the key
	bool				overridden;		// two of the key's rows differ in type or DEFAULT
	bool				hidesEdited;	// the standing row is NOEDIT over an ancestor's row with FGD text
	idStr				defaults;		// every row's DEFAULT in chain order: " \"D\"", or " NODEF"
};

/*
================
FGD_CollectSchemaKeys

K( decl ): one entry per key of decl's spawnclass chain (idGame::GetSchemaKeys, the root class first), NOEDIT rows
included. A key listed again further down the chain keeps its slot and takes the more derived row, so a NOEDIT row
there drops the ancestor's FGD line from the class; the walk marks it, and the drift pass, which visits each decl once,
warns. The schema block and the drift both read this walk.
================
*/
static void FGD_CollectSchemaKeys( const idDeclEntityDef* decl, idList<fgdSchemaKey_t>& keys )
{
	keys.SetNum( 0 );

	const idKeyValue* spawnclass = FGD_FindInheritedKey( decl, "spawnclass" );
	idList<const schemaKey_t*> chain;
	if( spawnclass == NULL || !game->GetSchemaKeys( spawnclass->GetValue(), chain ) )
	{
		return;
	}

	for( int i = 0; i < chain.Num(); i++ )
	{
		const schemaKey_t* row = chain[ i ];
		if( row->key == NULL )
		{
			continue;
		}
		assert( row->type > SCHEMA_KEY_NONE && row->type <= SCHEMA_KEY_STRING );

		const char* rowDefault = ( row->defaultValue != NULL ) ? va( " \"%s\"", row->defaultValue ) : " NODEF";

		int slot = 0;
		while( slot < keys.Num() && idStr::Icmp( keys[ slot ].row->key, row->key ) != 0 )
		{
			slot++;
		}

		if( slot < keys.Num() )
		{
			fgdSchemaKey_t& key = keys[ slot ];
			key.overridden |= ( row->type != key.row->type || !FGD_IsSameDefault( row->defaultValue, key.row->defaultValue ) );
			key.hidesEdited = ( row->editor == NULL && ( key.row->editor != NULL || key.hidesEdited ) );
			key.defaults += rowDefault;
			key.row = row;
		}
		else
		{
			fgdSchemaKey_t& key = keys.Alloc();
			key.row = row;
			key.overridden = false;
			key.hidesEdited = false;
			key.defaults = rowDefault;
		}
	}
}

/*
================
FGD_WriteDefault

The " : default" of a property line by its value type, a schemaKeyType_t: an integer or a bool unquoted and whole (a
quoted integer default does not parse, and a decimal one warns "Found float default value for integer property" before
TrenchBroom truncates it to the int atoi gives, FgdParser.cpp parseDefaultIntegerValue), a float unquoted when whole and
quoted when not (FGD convention; TrenchBroom warns only on an unquoted decimal), a string quoted. An empty value, or a
number type whose value is no number, prints none.
================
*/
static void FGD_WriteDefault( idFile* file, int valueType, const char* value )
{
	if( valueType == SCHEMA_KEY_STRING )
	{
		if( value[ 0 ] != '\0' )
		{
			file->Printf( " : \"%s\"", value );
		}
	}
	else if( FGD_IsNumber( value ) )
	{
		if( valueType != SCHEMA_KEY_FLOAT )
		{
			file->Printf( " : %d", atoi( value ) );
		}
		else if( idStr::FindChar( value, '.' ) == -1 )
		{
			file->Printf( " : %s", value );
		}
		else
		{
			file->Printf( " : \"%s\"", value );
		}
	}
}
//puncho end

/*
================
FGD_CollectEvars

Appends the editor_* declarations of dict in key order. With the child's keys first, the child's
declaration of a name comes first, and the lookups take the first match.
================
*/
static void FGD_CollectEvars( const idDict& dict, idList<LocalEvar_t>& evars )
{
	for( int k = 0; k < dict.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = dict.GetKeyVal( k );

		for( int i = 0; i < NumEvarPrefixes; i++ )
		{
			const int prefixLen = idStr::Length( EvarPrefixes[i].prefix );
			if( kv->GetKey().Icmpn( EvarPrefixes[i].prefix, prefixLen ) == 0 )
			{
				LocalEvar_t ev;
				ev.fullname = kv->GetKey();
				kv->GetKey().Right( kv->GetKey().Length() - prefixLen, ev.name );
				ev.desc = kv->GetValue();
				ev.type = EvarPrefixes[i].type;
				evars.Append( ev );
				break;
			}
		}
	}
}

/*
================
FGD_IsExported

Decides whether an entityDef is written to FGD file fileIndex (0 all, 1 all-and-models, 2 slim,
3 slim-and-models, 4 multiplayer); both passes in ExportEntityDefsToTrenchBroom_f call it, so the
pass that resolves base() classes and the pass that writes them cannot disagree.
================
*/
static bool FGD_IsExported( const idDeclEntityDef* decl, const int fileIndex, const idStrList& ignoreList )
{
	// only include entityDefs with "editor_" values in them
	if( !decl->dict.MatchPrefix( "editor_" ) )
	{
		bool parentHasEditorKeys = false;

		// a decl whose chain ends at the depth cap counts as not exported
		const idDeclEntityDef* parent = FGD_FindParent( decl );
		for( int depth = 0; parent != NULL && depth < FGD_MAX_INHERIT_DEPTH; depth++ )
		{
			if( parent->dict.MatchPrefix( "editor_" ) )
			{
				parentHasEditorKeys = true;
				break;
			}

			parent = FGD_FindParent( parent );
		}

		if( !parentHasEditorKeys )
		{
			return false;
		}
	}

	if( fileIndex > 1 )
	{
		// ignore entities that begin with those prefices
		for( int i = 0; i < ignoreList.Num(); i++ )
		{
			const char* ignoreStr = ignoreList[ i ].c_str();
			if( idStr::Icmpn( decl->GetName(), ignoreStr, ( int )strlen( ignoreStr ) ) == 0 )
			{
				return false;
			}
		}
	}

	// ignore autogenerated model definitions for slim FGD
	bool genmodel = false;
	if( idStr::Icmpn( decl->GetName(), "genmodel_", 9 ) == 0 )
	{
		genmodel = true;
	}

	// filter multiplayer entities
	bool multiplayer = ( idStr::FindText( decl->GetName(), "_mp", false ) != -1 ||
						 idStr::FindText( decl->GetName(), "team_ctf", false ) != -1 ||
						 idStr::FindText( decl->GetName(), "_coop", false ) != -1 );

	if( fileIndex == 4 )
	{
		return ( multiplayer && !genmodel );
	}

	if( multiplayer )
	{
		return false;
	}

	if( ( fileIndex % 2 ) == 0 && genmodel )
	{
		return false;
	}

	return true;
}

#include <d3xp/anim/Anim.h> // idDeclModelDef

/*
================
idDeclManagerLocal::ExportEntityDefsToTrenchBroom_f

Writes the entityDefs with editor_* keys, their own or an ancestor's, to _tb/fgd/DOOM-3-*.fgd.
A class whose spawnclass is idLight also gets FGD_LIGHT_KEYS, the light keys the engine reads.
Every class gets its spawnclass's schema keys (K9), and _tb/fgd/schema-drift.txt lists each def
value that differs from its schema row's DEFAULT (schema lines) and each key whose rows differ
inside one class chain (override lines).
================
*/
void idDeclManagerLocal::ExportEntityDefsToTrenchBroom_f( const idCmdArgs& args )
{
	extern idCVar postLoadExportModels;

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	// reload entities and skip "inherit" parsing because EDITOR_EXPORTDEFS is set
	declManagerLocal.Reload( true );

	int count = declManagerLocal.linearLists[ DECL_ENTITYDEF ].Num();

	static idList< const idDeclEntityDef*, TAG_IDLIB_LIST_DECL > defsSorted;//( count );
	defsSorted.AssureSize( count );

	for( int i = 0; i < count; i++ )
	{
		const idDeclEntityDef* decl = static_cast< const idDeclEntityDef* >( declManagerLocal.FindType( DECL_ENTITYDEF, declManagerLocal.linearLists[ DECL_ENTITYDEF ][ i ]->GetName(), false ) );

		defsSorted[ i ] = decl;
	}

	defsSorted.SortWithTemplate( idSort_CompareEntityDefEntity() );

	// the inherit walks below stop quietly at a missing or defaulted parent, so name each one once here
	for( int i = 0; i < count; i++ )
	{
		const idKeyValue* kv = defsSorted[ i ]->dict.MatchPrefix( "inherit", NULL );
		if( kv != NULL && FGD_FindParent( defsSorted[ i ] ) == NULL )
		{
			common->Warning( "entityDef '%s' inherits unknown '%s'", defsSorted[ i ]->GetName(), kv->GetValue().c_str() );
		}
	}

	bool exportModels = false;

	if( !idStr::Icmp( args.Argv( 1 ), "nomodels" ) )
	{
		exportModels = false;
		common->Printf( "exporting entity decls to FGDs without models:\n" );
	}
	else
	{
		exportModels = true;
		common->Printf( "exporting entity decls to FGDs with models:\n" );
	}

	if( exportModels )
	{
		postLoadExportModels.SetBool( true );
	}

	idStrList filenames;
	filenames.AddUnique( "all" );
	filenames.AddUnique( "all-and-models" );
	filenames.AddUnique( "slim" );
	filenames.AddUnique( "slim-and-models" );
	filenames.AddUnique( "multiplayer" );

	idStrList ignoreList;

	// maps
	ignoreList.AddUnique( "admin" );
	ignoreList.AddUnique( "alphalabs1" );
	ignoreList.AddUnique( "alphalabs2" );
	ignoreList.AddUnique( "alphalabs3" );
	ignoreList.AddUnique( "caverns" );
	ignoreList.AddUnique( "cin" );
	ignoreList.AddUnique( "comm1" );
	ignoreList.AddUnique( "commoutside" );
	ignoreList.AddUnique( "cpu1" );
	ignoreList.AddUnique( "cpuboss" );
	ignoreList.AddUnique( "delta" );
	ignoreList.AddUnique( "ending" );
	ignoreList.AddUnique( "enpro" );
	ignoreList.AddUnique( "erebus" );
	ignoreList.AddUnique( "hell" );
	ignoreList.AddUnique( "maledict" );
	ignoreList.AddUnique( "marscity" );
	ignoreList.AddUnique( "monorail" );
	ignoreList.AddUnique( "phobos2" );
	ignoreList.AddUnique( "recycling" );
	ignoreList.AddUnique( "ronn" );
	ignoreList.AddUnique( "seeker" );
	ignoreList.AddUnique( "site3" );
	ignoreList.AddUnique( "ss" );
	ignoreList.AddUnique( "test" );
	ignoreList.AddUnique( "underground" );
	ignoreList.AddUnique( "lm_" );

	// xbox
	ignoreList.AddUnique( "xbox" );
	ignoreList.AddUnique( "xmarscity" );
	ignoreList.AddUnique( "xsp" );

	// misc
	ignoreList.AddUnique( "blooper" );
	ignoreList.AddUnique( "npc" );
	ignoreList.AddUnique( "zombie" );
	ignoreList.AddUnique( "space" );
	ignoreList.AddUnique( "static" );

	idStrList solidClassNames;
	solidClassNames.AddUnique( "worldspawn" );

	solidClassNames.AddUnique( "func_aas_obstacle" );
	solidClassNames.AddUnique( "func_aas_portal" );

	solidClassNames.AddUnique( "func_clipmodel" );
	solidClassNames.AddUnique( "func_damagable" );
	solidClassNames.AddUnique( "func_forcefield" );
	solidClassNames.AddUnique( "func_fracture" );
	solidClassNames.AddUnique( "func_liquid" );
	solidClassNames.AddUnique( "func_splinemover" );
	solidClassNames.AddUnique( "func_pendulum" );
	solidClassNames.AddUnique( "func_plat" );

	solidClassNames.AddUnique( "moveable_base_brick" );
	solidClassNames.AddUnique( "moveable_guardian_brick" );

	solidClassNames.AddUnique( "trigger_" );

	// mixed classes that need extra _model pendants
	solidClassNames.AddUnique( "func_door" );
	solidClassNames.AddUnique( "func_bobbing" );
	solidClassNames.AddUnique( "func_mover" );
	solidClassNames.AddUnique( "func_rotating" );
	solidClassNames.AddUnique( "func_elevator" );

	solidClassNames.AddUnique( "func_static" ); // misc_model
	solidClassNames.AddUnique( "func_group" );
	solidClassNames.AddUnique( "func_emissive" );
	solidClassNames.AddUnique( "func_riser" );
	solidClassNames.AddUnique( "func_vertexcolor" );
	solidClassNames.AddUnique( "func_mediavolume" );

	//puncho - P2.4b review: procedural node maps need the brush form (MapGraphCheck K3), which a point class
	// cannot hold in TrenchBroom; persistent maps may still write the point form by hand
	solidClassNames.AddUnique( "info_landmark" );

	for( int f = 0; f < filenames.Num(); f++ )
	{
		// the classes written to this file
		int totalEntitiesCount = 0;
		int totalModelsCount = 0;
		int totalSchemaKeysCount = 0;	//puncho - P2b.2.4: the schema block's lines

		idStr fgdFileName;
		fgdFileName.Format( "_tb/fgd/DOOM-3-%s.fgd", filenames[ f ].c_str() );
		idFileLocal file( fileSystem->OpenFileWrite( fgdFileName, "fs_basepath" ) );

		if( file == NULL )
		{
			common->Warning( "Failed to write entity declarations to %s", fgdFileName.c_str() );
			continue;
		}

		file->Printf( "// DOOM 3 BFG game definition file (.fgd) generated by %s\n\n", ENGINE_VERSION );

		// the multiplayer classes inherit from slim ones, so that file pulls slim in instead of standing alone
		const int includeIndex = ( f == filenames.FindIndex( "multiplayer" ) ) ? filenames.FindIndex( "slim" ) : -1;
		if( includeIndex != -1 )
		{
			file->Printf( "@include \"DOOM-3-%s.fgd\"\n\n", filenames[ includeIndex ].c_str() );
		}

		// first pass: every class this file defines or includes, so base() only names classes TrenchBroom can find
		idList< const idDeclEntityDef* > exportedDecls;
		idHashIndex exportedHash;
		for( int d = 0; d < count; d++ )
		{
			const idDeclEntityDef* decl = defsSorted[ d ];
			if( FGD_IsExported( decl, f, ignoreList ) || ( includeIndex != -1 && FGD_IsExported( decl, includeIndex, ignoreList ) ) )
			{
				exportedHash.Add( exportedHash.GenerateKey( decl->GetName(), false ), exportedDecls.Append( decl ) );
			}
		}

		for( int d = 0; d < count; d++ )
		{
			const idDeclEntityDef* decl = defsSorted[ d ];

			if( !FGD_IsExported( decl, f, ignoreList ) )
			{
				continue;
			}

			totalEntitiesCount++;

			// EDITOR_EXPORTDEFS skips inherit resolution, so decl->dict holds only the decl's own keys.
			// Fold every ancestor this file does not define into the child (the child wins), and name
			// the nearest ancestor it does define as base() so TrenchBroom inherits the rest from there.
			const idDeclEntityDef* baseDecl = NULL;
			idList< const idDeclEntityDef* > foldedDecls;
			idDict mergedDict = decl->dict;

			// the decl and foldedDecls checks stop circular inheritance
			const idDeclEntityDef* ancestor = FGD_FindParent( decl );
			while( ancestor != NULL && ancestor != decl && foldedDecls.FindIndex( ancestor ) == -1 )
			{
				const int key = exportedHash.GenerateKey( ancestor->GetName(), false );
				for( int i = exportedHash.First( key ); i != -1; i = exportedHash.Next( i ) )
				{
					if( exportedDecls[ i ] == ancestor )
					{
						baseDecl = ancestor;
						break;
					}
				}

				if( baseDecl != NULL )
				{
					break;
				}

				foldedDecls.Append( ancestor );
				mergedDict.SetDefaults( &ancestor->dict );
				ancestor = FGD_FindParent( ancestor );
			}

			// The editor_* declarations of baseDecl and its ancestors, used only to type a key this class
			// sets itself: TrenchBroom lets the child's property hide the base's, so an untyped child key
			// would lose the base's type and description. They never add keys.
			idList<LocalEvar_t> baseEvars;
			const idDeclEntityDef* baseAncestor = baseDecl;
			for( int depth = 0; baseAncestor != NULL && depth < FGD_MAX_INHERIT_DEPTH; depth++ )
			{
				FGD_CollectEvars( baseAncestor->dict, baseEvars );
				baseAncestor = FGD_FindParent( baseAncestor );
			}

			// A concrete editor_mins vector marks a point entity. "?" only says the bounds come from the
			// model or the brushes (env_chain and moveable_base are point entities with "?"), so then,
			// as without editor_mins, the name decides.
			bool solidClass = false;
			const idKeyValue* minsKv = mergedDict.FindKey( "editor_mins" );
			if( minsKv == NULL || minsKv->GetValue().Cmp( "?" ) == 0 )
			{
				for( int i = 0; i < solidClassNames.Num(); i++ )
				{
					const char* solidStr = solidClassNames[ i ].c_str();
					if( idStr::Icmpn( decl->GetName(), solidStr, ( int )strlen( solidStr ) ) == 0 )
					{
						solidClass = true;
						break;
					}
				}
			}

			// trigger_relay, and the _model/_amodel classes that carry a model() below, stay point entities
			// although their names match the prefixes above (func_mover_amodel's editor_mins is "?")
			if( idStr::Icmp( decl->GetName(), "trigger_relay" ) == 0 ||
					idStr::FindText( decl->GetName(), "_model", false ) != -1 || idStr::FindText( decl->GetName(), "_amodel", false ) != -1 )
			{
				solidClass = false;
			}

			//
			// build header
			//
			if( solidClass )
			{
				file->Printf( "@SolidClass " );
			}
			//else if( baseclass )
			//{
			//	file->Printf( "@BaseClass " );
			//}
			else
			{
				file->Printf( "@PointClass " );
			}

			if( baseDecl != NULL )
			{
				// the canonical name: the raw inherit value may differ in case, and TrenchBroom compares exactly
				file->Printf( "base(%s) ", baseDecl->GetName() );
			}

			// take the description from the decl or, failing that, the nearest folded ancestor that has one;
			// the walk covers the decl and the folded ancestors, never baseDecl
			const idDict* usageDict = &decl->dict;
			for( int i = 0; i < foldedDecls.Num() && !usageDict->MatchPrefix( "editor_usage" ); i++ )
			{
				usageDict = &foldedDecls[ i ]->dict;
			}

			idStr text = "";
			const idKeyValue* kv = usageDict->MatchPrefix( "editor_usage" );
			while( kv != NULL )
			{
				text += kv->GetValue();
				if( !kv->GetValue().Length() || ( text[ text.Length() - 1 ] != '\n' ) )
				{
					text += "\n";
				}
				kv = usageDict->MatchPrefix( "editor_usage", kv );
			}

			// The loop above ends every line with '\n', so the trailing whitespace goes, and a class whose
			// editor_usage is empty ends up with no text. An empty result is left to TrenchBroom's
			// inheritance: it copies the base() description only into a class that has none at all, so
			// with a base() the class prints no description, and "No description" is only for classes
			// without a base().
			text.StripTrailingWhitespace();
			if( text.IsEmpty() && baseDecl == NULL )
			{
				text = "No description";
			}

			idVec3 color;
			if( mergedDict.GetVector( "editor_color", "0 0 1", color ) )
			{
				int rgb[ 3 ] = { int( color.x * 255 ) & 0xFF, int( color.y * 255 ) & 0xFF, int( color.z * 255 ) & 0xFF };

				// TrenchBroom reads a color whose components are all <= 1 as 0..1 floats
				if( rgb[ 0 ] <= 1 && rgb[ 1 ] <= 1 && rgb[ 2 ] <= 1 )
				{
					for( int i = 0; i < 3; i++ )
					{
						if( rgb[ i ] != 0 )
						{
							rgb[ i ] = 2;
						}
					}
				}

				file->Printf( "color(%i %i %i) ", rgb[ 0 ], rgb[ 1 ], rgb[ 2 ] );
			}

#if 0
			//if( idStr::Icmp( decl->GetName(), "monster_zombie_maint_bald" ) == 0 )
			if( idStr::Icmp( decl->GetName(), "monster_demon_imp" ) == 0 )
			{
				text += " ";
			}
#endif

			// write size of entity

			idVec3 size;
			idBounds bounds;
			bool writeSize = false;

			if( mergedDict.GetVector( "mins", NULL, bounds[0] ) && mergedDict.GetVector( "maxs", NULL, bounds[1] ) )
			{
				if( bounds[0][0] > bounds[1][0] || bounds[0][1] > bounds[1][1] || bounds[0][2] > bounds[1][2] )
				{
					//gameLocal.Error( "Invalid bounds '%s'-'%s' on entity '%s'", bounds[0].ToString(), bounds[1].ToString(), name.c_str() );
				}
				else
				{
					writeSize = true;
				}
			}
			else if( mergedDict.GetVector( "size", NULL, size ) )
			{
				if( ( size.x < 0.0f ) || ( size.y < 0.0f ) || ( size.z < 0.0f ) )
				{
					//gameLocal.Error( "Invalid size '%s' on entity '%s'", size.ToString(), name.c_str() );
				}
				else
				{
					bounds[0].Set( size.x * -0.5f, size.y * -0.5f, 0.0f );
					bounds[1].Set( size.x * 0.5f, size.y * 0.5f, size.z );

					writeSize = true;
				}
			}
			else
			{
				idStr str;
				mergedDict.GetString( "editor_mins", "", str );
				if( str != "?" )
				{
					if( mergedDict.GetVector( "editor_mins", "0 0 0", bounds[0] ) && mergedDict.GetVector( "editor_maxs", "0 0 0", bounds[1] ) )
					{
						writeSize = true;
					}
				}
			}

			// a brush entity's size comes from its brushes, TrenchBroom warns on a size() for it; a box that
			// is flat on any axis cannot be clicked, TrenchBroom's default box serves better
			if( writeSize && !solidClass )
			{
				const int mins[ 3 ] = { int( bounds[0].x ), int( bounds[0].y ), int( bounds[0].z ) };
				const int maxs[ 3 ] = { int( bounds[1].x ), int( bounds[1].y ), int( bounds[1].z ) };
				if( maxs[ 0 ] > mins[ 0 ] && maxs[ 1 ] > mins[ 1 ] && maxs[ 2 ] > mins[ 2 ] )
				{
					file->Printf( "size(%i %i %i, %i %i %i) ", mins[ 0 ], mins[ 1 ], mins[ 2 ], maxs[ 0 ], maxs[ 1 ], maxs[ 2 ] );
				}
			}

			// collect editor specific spawn flags, the child's first
			idList<LocalEvar_t> evars;
			FGD_CollectEvars( mergedDict, evars );

			idDict dictToWrite;

			if( idStr::Icmp( decl->GetName(), "light" ) == 0 )
			{
				// entityDef light

				// add missing property to control the radius

				LocalEvar_t ev;
				ev.fullname = "editor_int light";
				ev.name = "light";
				ev.desc = "light radius";
				ev.type = EVAR_INT;
				evars.Append( ev );

				dictToWrite.Set( "light", "300" );
			}

			if( idStr::Icmp( decl->GetName(), "light" ) == 0 ||
					idStr::Icmp( decl->GetName(), "misc_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_animate" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_bobbing_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_door_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_elevator_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_mover_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_mover_amodel" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_plat_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_rotating_model" ) == 0 )
			{
				// entities with dynamic models

				LocalEvar_t ev;
				ev.fullname = "editor_model model";
				ev.name = "model";
				ev.desc = "Model Selection (ex mapobjects/model.obj)";
				ev.type = EVAR_MODEL;
				evars.Append( ev );

				ev.fullname = "editor_model proxymodel";
				ev.name = "proxymodel";
				ev.desc = "A proxy model in OBJ file format automatically set by RBDoom so it can be displayed in TrenchBroom";
				ev.type = EVAR_MODEL;
				evars.Append( ev );
			}

			for( int i = 0; i < mergedDict.GetNumKeyVals(); i++ )
			{
				kv = mergedDict.GetKeyVal( i );

				if( kv->GetKey().IcmpPrefix( "editor_" ) == 0 )
				{
					continue;
				}

				if( kv->GetKey().Icmp( "classname" ) == 0 )
				{
					continue;
				}

				if( kv->GetKey().Icmp( "inherit" ) == 0 )
				{
					continue;
				}

				// TODO FIXME cinematic md5camera animations
				//if( kv->GetKey().IcmpPrefix( "anim" ) == 0 )
				//{
				//	continue;
				//}

				// is it an editor var or a regular spawn argument?
				LocalEvar_t* ev = nullptr;
				int vc = evars.Num();
				for( int j = 0; j < vc; j++ )
				{
					if( evars[ j ].fullname.Icmp( kv->GetKey() ) == 0 )
					{
						ev = &evars[ j ];
						break;
					}
				}

				// don't print the descriptive editor var itself yet
				if( !ev )
				{
					//file->Printf( "\t%s(string)\n", kv->GetKey().c_str() );

					const idKeyValue* kv2 = dictToWrite.FindKey( kv->GetKey() );
					if( !kv2 )
					{
						dictToWrite.Set( kv->GetKey(), kv->GetValue() );
					}
				}
			}

			// add editor_vars that aren't already covered by the default vars
			for( int i = 0; i < evars.Num(); i++ )
			{
				const LocalEvar_t* ev = &evars[ i ];

				const idKeyValue* kv2 = dictToWrite.FindKey( ev->name );
				if( !kv2 )
				{
					dictToWrite.Set( ev->name, ev->desc );
				}
			}

			// export models as OBJ
			bool writeModel = false;
			idStrStatic< MAX_OSPATH > exportedModelFileName;

			if( idStr::Icmp( decl->GetName(), "light" ) != 0 &&
					idStr::Icmp( decl->GetName(), "misc_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_animate" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_bobbing_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_door_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_elevator_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_mover_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_mover_amodel" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_plat_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_rotating_model" ) != 0 )
			{
				// the real spawnarg: dictToWrite holds an editor var's description as the value of a key
				// the decl does not set, and a model the decl does not set is inherited from base()
				const idKeyValue* kv = mergedDict.FindKey( "model" );
				if( kv )
				{
					if( kv->GetValue().Length() )
					{
						declManager->MediaPrint( "Precaching model %s\n", kv->GetValue().c_str() );

						// HACK
						writeModel = true;

						// precache model/animations; a model that fails to load gets no proxy path
						const idDeclModelDef* modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, kv->GetValue(), false ) );
						if( modelDef != NULL )
						{
							idRenderModel* renderModel = modelDef->ModelHandle();
							if( renderModel != NULL && !renderModel->IsDefaultModel() )
							{
								exportedModelFileName = "_tb/";
								exportedModelFileName.AppendPath( renderModel->Name() );
								exportedModelFileName.SetFileExtension( ".obj" );
							}
						}
						else
						{
							// there is no modelDef so use direct path
							idRenderModel* renderModel = renderModelManager->FindModel( kv->GetValue() );
							if( renderModel != NULL && !renderModel->IsDefaultModel() )
							{
								exportedModelFileName = "_tb/";
								exportedModelFileName.AppendPath( kv->GetValue() );
								exportedModelFileName.SetFileExtension( ".obj" );
							}
						}
					}
				}
			}

			// TrenchBroom warns on a model() for a brush entity, as it does for size()
			if( writeModel && !exportedModelFileName.IsEmpty() && !solidClass )
			{
				file->Printf( "model({ \"path\": \"%s\" }) ", FGD_CleanString( exportedModelFileName ).c_str() );
				totalModelsCount++;
			}
			else if( idStr::Icmp( decl->GetName(), "misc_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_animate" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_bobbing_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_door_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_elevator_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_mover_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_mover_amodel" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_plat_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_rotating_model" ) == 0 )
			{
				// dynamic model that prefers a TB specific proxymodel
				file->Printf( "model({{\n\tproxymodel -> { \"path\": proxymodel },\n\t{ \"path\": model }\n}})" );
			}
			else if( idStr::Icmp( decl->GetName(), "light" ) == 0 )
			{
				// default light sprite for TB editor sprites branch
				//file->Printf( "model({ \"path\": \"sprites/light-bulb.png\", \"scale\": 0.03125 }) " );

				file->Printf( "model({{\n\tproxymodel -> { \"path\": proxymodel },\n\t{ \"path\": \"sprites/light-bulb.png\", \"scale\": 0.03125 }\n}})" );
			}
			else if( idStr::Icmp( decl->GetName(), "speaker" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/speaker.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "env_probe" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/360-degree.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "ai_", 3 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/ai.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "info_vacuum", 11 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/air-conditioning.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "info_location", 13 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/information.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "item_objective", 14 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/objective.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "path_", 5 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/waypoint.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "func_emitter" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/bonfire.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "func_fx" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/fx.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "target_null" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/info_notnull.png\", \"scale\": 0.25 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "target_checkpoint" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/security-gate.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "target_", 7 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/gamepad.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "trigger_relay" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/joystick.png\", \"scale\": 0.03125 }) " );
			}
			else
			{
				const idKeyValue* kv = dictToWrite.FindKey( "spawnclass" );
				if( kv && kv->GetValue().Length() && idStr::Icmp( kv->GetValue(), "idCameraAnim" ) == 0 )
				{
					file->Printf( "model({ \"path\": \"sprites/camera.png\", \"scale\": 0.03125 }) " );
				}
			}

			if( text.IsEmpty() )
			{
				file->Printf( "= %s\n", decl->GetName() );
			}
			else
			{
				file->Printf( "= %s : \"%s\"\n", decl->GetName(), FGD_CleanString( text ).c_str() );
			}
			file->Printf( "[\n" );

			//puncho - P2b.2.4: every key this class has printed (K9, the one emitted-key set), tested before each line below so
			// that no key prints twice. idDict::FindKey compares keys ignoring case, stricter than TrenchBroom's exact match:
			// two spellings of one key print once
			idDict emitted;

			const bool lightClass = ( idStr::Icmp( decl->GetName(), "light" ) == 0 );
			if( lightClass )
			{
				// RB: hardcode for now to have proper light styles combobox names
				// -1 is the engine's own default for "style", no light style at all
				file->Printf(
					"\tstyle(Choices) : \"Appearance\" : -1 =\n"
					"\t[\n"
					"\t\t-1 : \"None (engine default)\"\n"
					"\t\t0 : \"Normal\"\n"
					"\t\t10: \"Fluorescent flicker\"\n"
					"\t\t2 : \"Slow, strong pulse\"\n"
					"\t\t11: \"Slow pulse, noblack\"\n"
					"\t\t5 : \"Gentle pulse\"\n"
					"\t\t1 : \"Flicker A\"\n"
					"\t\t6 : \"Flicker B\"\n"
					"\t\t3 : \"Candle A\"\n"
					"\t\t7 : \"Candle B\"\n"
					"\t\t8 : \"Candle C\"\n"
					"\t\t4 : \"Fast strobe\"\n"
					"\t\t9 : \"Slow strobe\"\n"
					"\t]\n" );
				emitted.Set( "style", "" );
			}

			// every class but worldspawn can be named and can target others
			const bool linkClass = ( idStr::Icmp( decl->GetName(), "worldspawn" ) != 0 );

			for( int i = 0; i < dictToWrite.GetNumKeyVals(); i++ )
			{
				kv = dictToWrite.GetKeyVal( i );

				idStr cleanKey = kv->GetKey();
				if( cleanKey.Icmp( "color" ) == 0 )
				{
					cleanKey = "_color";
				}

				// Keys TrenchBroom must not offer: an FGD key cannot hold whitespace, and a substitute
				// would not be the engine's key; origin belongs to TrenchBroom, and a default there would
				// move the entity; a key printed already, as the light's style in the Choices block above.
				if( kv->GetKey().Find( ' ' ) != -1 || kv->GetKey().Find( '\t' ) != -1 ||
						kv->GetKey().Icmp( "origin" ) == 0 ||
						emitted.FindKey( cleanKey ) != NULL )
				{
					continue;
				}

				// is it an editor var or a regular spawn argument? A key that only the base declares
				// keeps the base's type and description
				const LocalEvar_t* ev = NULL;
				for( int j = 0; j < evars.Num() && ev == NULL; j++ )
				{
					if( evars[ j ].name.Icmp( kv->GetKey() ) == 0 )
					{
						ev = &evars[ j ];
					}
				}

				for( int j = 0; j < baseEvars.Num() && ev == NULL; j++ )
				{
					if( baseEvars[ j ].name.Icmp( kv->GetKey() ) == 0 )
					{
						ev = &baseEvars[ j ];
					}
				}

				// regular spawn arguments are plain strings without a description
				int evarType = ( ev != NULL ) ? ev->type : EVAR_STRING;
				idStr desc = FGD_CleanString( ( ev != NULL ) ? ev->desc.c_str() : "" );
				const idStr value = FGD_CleanString( kv->GetValue() );

				// a value equal to the description was filled in from the editor var itself, it is no default
				const bool hasDefault = ( !value.IsEmpty() && desc.Icmp( value ) != 0 );

				const char* typeName;
				int valueType;	//puncho - P2b.2.4 (review): the default's schemaKeyType_t, for FGD_WriteDefault
				switch( evarType )
				{
					case EVAR_INT :
						typeName = "integer";
						valueType = SCHEMA_KEY_INTEGER;
						break;

					case EVAR_FLOAT :
						typeName = "float";
						valueType = SCHEMA_KEY_FLOAT;
						break;

					case EVAR_BOOL :
						typeName = "choices";
						valueType = SCHEMA_KEY_BOOL;
						break;

					case EVAR_COLOR :
						typeName = "color1";
						valueType = SCHEMA_KEY_STRING;
						break;

					case EVAR_MATERIAL :
					case EVAR_MODEL :
					case EVAR_GUI :
					case EVAR_SOUND :
					case EVAR_STRING :
					default:
						typeName = "string";
						valueType = SCHEMA_KEY_STRING;
						break;
				}

				const char* linkType = linkClass ? FGD_LinkType( cleanKey ) : NULL;
				if( linkType != NULL )
				{
					const bool nameKey = ( cleanKey.Cmp( "name" ) == 0 );

					evarType = EVAR_STRING;
					typeName = linkType;
					valueType = SCHEMA_KEY_STRING;
					if( desc.IsEmpty() )
					{
						if( nameKey )
						{
							desc = FGD_NAME_DESC;
						}
						else if( cleanKey.CmpPrefix( "target" ) == 0 )
						{
							desc = FGD_TARGET_DESC;
						}
						else
						{
							desc = FGD_LINK_DESC;
						}
					}
				}

				// the spawnclass comes from the entityDef and must not be edited; so do dmapOnly and mapOnlyKind,
				// whose map values are never read (idDeclEntityDef::IsMapOnlyClass and idMapLandmarks::MapOnlyKind
				// read the def)
				const char* readOnly = ( cleanKey.Icmp( "spawnclass" ) == 0 || cleanKey.Icmp( "dmapOnly" ) == 0 || cleanKey.Icmp( "mapOnlyKind" ) == 0 ) ? " readonly" : "";

				file->Printf( "\t%s(%s)%s : \"%s\"", cleanKey.c_str(), typeName, readOnly, desc.c_str() );

				if( hasDefault )
				{
					FGD_WriteDefault( file, valueType, value.c_str() );	//puncho - P2b.2.4 (review): the schema block's rule too
				}

				file->Printf( "%s", ( evarType == EVAR_BOOL ) ? FGD_BOOL_CHOICES : "\n" );
				emitted.Set( cleanKey, "" );
			}

			if( linkClass )
			{
				FGD_WriteLinkProperties( file, emitted.FindKey( "name" ) != NULL, emitted.FindKey( "target" ) != NULL );
				emitted.Set( "name", "" );
				emitted.Set( "target", "" );
			}

			//puncho start - P2b.2.4: the schema keys (K9): K( class ) less the standing rows with no FGD text, the keys dictToWrite
			// holds, the keys printed above, the keys base()'s chain prints already as a def value or an editor var, and the
			// (key, default) pairs of K( baseDecl ), which TrenchBroom inherits through base(); a key whose default changes
			// below the base is written again. Keys compare ignoring case, as FindKey does.
			idList<fgdSchemaKey_t> schemaKeys;
			idList<fgdSchemaKey_t> baseSchemaKeys;
			FGD_CollectSchemaKeys( decl, schemaKeys );
			if( baseDecl != NULL )
			{
				FGD_CollectSchemaKeys( baseDecl, baseSchemaKeys );
			}
			for( int i = 0; i < schemaKeys.Num(); i++ )
			{
				const schemaKey_t* row = schemaKeys[ i ].row;
				if( row->editor == NULL || dictToWrite.FindKey( row->key ) != NULL || emitted.FindKey( row->key ) != NULL )
				{
					continue;
				}

				bool inherited = ( FGD_FindInheritedKey( baseDecl, row->key ) != NULL );
				for( int j = 0; j < baseEvars.Num() && !inherited; j++ )
				{
					inherited = ( baseEvars[ j ].name.Icmp( row->key ) == 0 );
				}

				for( int j = 0; j < baseSchemaKeys.Num() && !inherited; j++ )
				{
					const schemaKey_t* baseRow = baseSchemaKeys[ j ].row;
					if( idStr::Icmp( baseRow->key, row->key ) == 0 )
					{
						inherited = ( baseRow->editor != NULL && FGD_IsSameDefault( baseRow->defaultValue, row->defaultValue ) );
						break;
					}
				}

				if( inherited )
				{
					continue;
				}

				// the row's DEFAULT, none for NODEF: a key the def chain sets never reaches here, since dictToWrite (the decl
				// and the ancestors folded into it) or base()'s chain prints it with the def's value (Q14)
				const char* value = ( row->defaultValue != NULL ) ? row->defaultValue : "";
				file->Printf( "\t%s(%s) : \"%s\"", row->key, FGD_SCHEMA_TYPES[ row->type ], FGD_CleanString( row->editor ).c_str() );
				FGD_WriteDefault( file, row->type, FGD_CleanString( value ).c_str() );
				file->Printf( "%s", ( row->type == SCHEMA_KEY_BOOL ) ? FGD_BOOL_CHOICES : "\n" );
				emitted.Set( row->key, "" );
				totalSchemaKeysCount++;
			}
			//puncho end

			// the keys the engine reads for a light, each unless a line above printed it, so a key the class declares
			// keeps that declaration
			if( idStr::Icmp( mergedDict.GetString( "spawnclass" ), "idLight" ) == 0 )
			{
				for( int i = 0; i < FGD_NUM_LIGHT_KEYS; i++ )
				{
					const fgdLightKey_t& lightKey = FGD_LIGHT_KEYS[ i ];
					if( emitted.FindKey( lightKey.key ) != NULL )
					{
						continue;
					}

					file->Printf( "\t%s(%s) : \"%s\"", lightKey.key, lightKey.type, lightKey.desc );

					if( lightKey.defaultValue != NULL )
					{
						// as for the editor vars: a whole number unquoted, a decimal or a word quoted. Not FGD_WriteDefault:
						// emit_falloff and emit_pattern are choices keys whose defaults are words, which it prints for a
						// string only, and the table carries the FGD type name, not a value type
						if( idStr::Icmp( lightKey.type, "string" ) != 0 && FGD_IsNumber( lightKey.defaultValue ) && idStr::FindChar( lightKey.defaultValue, '.' ) == -1 )
						{
							file->Printf( " : %s", lightKey.defaultValue );
						}
						else
						{
							file->Printf( " : \"%s\"", lightKey.defaultValue );
						}
					}

					file->Printf( "%s", ( lightKey.choices != NULL ) ? lightKey.choices : "\n" );
					emitted.Set( lightKey.key, "" );
				}
			}

			file->Printf( "]\n\n" );


		}

		file->Flush();

		common->Printf( "\nData written to %s\n", fgdFileName.c_str() );
		common->Printf( "----------------------------\n" );
		common->Printf( "Wrote %d Entities.\n", totalEntitiesCount );
		common->Printf( "Wrote %d Models.\n", totalModelsCount );
		common->Printf( "Wrote %d Schema Keys.\n", totalSchemaKeysCount );	//puncho - P2b.2.4

	}

	//puncho start - P2b.2.4: the schema drift (K9, Q14), never an error. Per decl exported to any file, over K( decl ):
	// "decl<TAB>key<TAB>override "D1" "D2" ..." for a key whose rows differ in type or DEFAULT inside the spawnclass's chain,
	// every row's DEFAULT in chain order (NODEF unquoted), and "decl<TAB>key<TAB>schema "D" def "V"" when the def sets the
	// key to a value other than the standing row's DEFAULT (the def's value is the one spawned); numbers compare as
	// numbers, anything else as text. A standing NOEDIT row over an ancestor's row with FGD text is a warning here, once
	// per decl: the walk drops that line from the class's FGD block
	{
		idStrList driftLines;
		idList<fgdSchemaKey_t> schemaKeys;
		for( int d = 0; d < count; d++ )
		{
			const idDeclEntityDef* decl = defsSorted[ d ];

			bool exported = false;
			for( int f = 0; f < filenames.Num() && !exported; f++ )
			{
				exported = FGD_IsExported( decl, f, ignoreList );
			}

			if( !exported )
			{
				continue;
			}

			FGD_CollectSchemaKeys( decl, schemaKeys );
			for( int i = 0; i < schemaKeys.Num(); i++ )
			{
				const fgdSchemaKey_t& key = schemaKeys[ i ];
				if( key.overridden )
				{
					driftLines.Append( va( "%s\t%s\toverride%s", decl->GetName(), key.row->key, key.defaults.c_str() ) );
				}

				if( key.hidesEdited )
				{
					common->Warning( "entityDef '%s': a NOEDIT row of '%s' hides the FGD line of an ancestor class's row", decl->GetName(), key.row->key );
				}

				const idKeyValue* defKv = FGD_FindInheritedKey( decl, key.row->key );
				if( key.row->defaultValue == NULL || defKv == NULL )
				{
					continue;
				}

				const char* defValue = defKv->GetValue().c_str();
				const char* rowDefault = key.row->defaultValue;
				const bool differ = ( FGD_IsNumber( defValue ) && FGD_IsNumber( rowDefault ) ) ?
									( atof( defValue ) != atof( rowDefault ) ) : ( idStr::Cmp( defValue, rowDefault ) != 0 );
				if( differ )
				{
					driftLines.Append( va( "%s\t%s\tschema \"%s\" def \"%s\"", decl->GetName(), key.row->key, rowDefault, defValue ) );
				}
			}
		}

		// by decl, then key: the tab sorts below every character of a name
		driftLines.SortWithTemplate( idSort_Str() );

		const char* driftFileName = "_tb/fgd/schema-drift.txt";
		idFileLocal driftFile( fileSystem->OpenFileWrite( driftFileName, "fs_basepath" ) );
		if( driftFile == NULL )
		{
			common->Warning( "Failed to write the schema drift to %s", driftFileName );
		}
		else
		{
			for( int i = 0; i < driftLines.Num(); i++ )
			{
				driftFile->Printf( "%s\n", driftLines[ i ].c_str() );
			}
			common->Printf( "Wrote %d Schema Drift Lines to %s.\n", driftLines.Num(), driftFileName );
		}
	}
	//puncho end

	com_editors &= ~EDITOR_EXPORTDEFS;

	if( exportModels )
	{
		postLoadExportModels.SetBool( false );
	}

	// Export parsing omits inheritance, so do not return to a running map.
	common->Printf( "FGD export complete; shutting down for a clean restart.\n" );
	cmdSystem->BufferCommandText( CMD_EXEC_INSERT, "quit\n" );
}

void idDeclManagerLocal::ExportImagesToTrenchBroom_f( const idCmdArgs& args )
{
	int totalImagesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "generated", ".bimage", true, true );

	CommandlineProgressBar progressBar( files->GetList().Num(), renderSystem->GetWidth(), renderSystem->GetHeight() );
	progressBar.Start();

	int	totalStart = Sys_Milliseconds();

	// ---- TRACK J ( the reviews of 2026-12-01, Neon 3 ): one picture a texture ----
	// a picture with a source has a mode-0 file ( foo#__0200 ) and, since image_mipFilter 1, a mode-1 one ( foo#__0200_m1;
	// a coverage map one at each threshold, foo#__1000_m1_cXX ), and all of them write the same _tb/foo.png. Their level 0,
	// the only one exported, is the same source picture encoded alike ( mode 1 changes the smaller levels: the farm's
	// exports in both modes agree byte for byte on every picture whose two files are of one use ), but only the file of
	// the current image_mipFilter is kept up to date with its source by the loads, so that one is exported: the current
	// mode's files first, then the others, each picture name written once. A file the format test below refuses writes
	// nothing and leaves its name to a sibling
	const bool exportMode1 = ( image_mipFilter.GetInteger() != 0 );
	idList<int> exportOrder;
	for( int pass = 0; pass < 2; pass++ )
	{
		for( int f = 0; f < files->GetList().Num(); f++ )
		{
			const char* hash = strchr( files->GetList()[ f ].c_str(), '#' );
			const bool fileMode1 = ( hash != NULL && idStr::FindText( hash, "_m1", false ) != -1 );
			if( ( fileMode1 == exportMode1 ) == ( pass == 0 ) )
			{
				exportOrder.Append( f );
			}
		}
	}
	idStrList exportedNames;
	idHashIndex exportedHash;
	int otherModeSkipped = 0;		// another mode's copy of a picture written
	int sameModeSkipped = 0;		// another file of a picture written in this mode: another use, or another coverage threshold
	// ---- END TRACK J ----

	for( int o = 0; o < exportOrder.Num(); o++ )
	{
		const int f = exportOrder[ o ];		// TRACK J ( Neon 3 )
		idStr imageName = files->GetList()[ f ];

		progressBar.Increment( true );

		if( idStr::Icmpn( imageName, "generated/images/env/maps/game/", 31 ) == 0 )
		{
			// skip HDR cache data
			continue;
		}

		if( idStr::FindText( imageName, "addnormals", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "heightmap", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "makealpha", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "makeintensity", false ) != -1 )
		{
			continue;
		}

		// ---- TRACK J ( WP-J12 ) ----
		// a normal map's _nv side file ( foo#__0300_nv ) is derived from its base, which is exported: both would write
		// the same _tb picture, the side file's through the plain DXT5 branch. WP-J12b's _nv2 files ( foo#__0300_nv2 ) too:
		// the search below is for "_nv" anywhere after the '#', not for the whole suffix
		const int generatedSuffix = imageName.Find( '#' );
		if( generatedSuffix >= 0 && idStr::FindText( imageName.c_str() + generatedSuffix, "_nv", false ) != -1 )
		{
			continue;
		}
		// the reviews of 2026-12-01 ( Neon 3 ): the picture's name, written once
		idStr exportStem = imageName;
		exportStem.StripLeadingOnce( "generated/images/" );
		const int exportStemEnd = exportStem.Find( '#' );
		if( exportStemEnd >= 0 )
		{
			exportStem.CapLength( exportStemEnd );
		}
		const int exportStemHash = idStr::IHash( exportStem.c_str() );
		bool exportedAlready = false;
		for( int e = exportedHash.First( exportStemHash ); e != -1 && !exportedAlready; e = exportedHash.Next( e ) )
		{
			exportedAlready = ( exportedNames[ e ].Icmp( exportStem ) == 0 );
		}
		if( exportedAlready )
		{
			const bool fileMode1 = ( generatedSuffix >= 0 && idStr::FindText( imageName.c_str() + generatedSuffix, "_m1", false ) != -1 );
			if( fileMode1 == exportMode1 )
			{
				sameModeSkipped++;
			}
			else
			{
				otherModeSkipped++;
			}
			continue;
		}
		// ---- END TRACK J ----

#if 0
		// only export decals for testing
		if( idStr::Icmpn( imageName, "generated/images/textures/decals/", 33 ) != 0 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "a_pipecap2a_d", false ) != -1 )
		{
			totalImagesCount++;
		}
#endif


		idFileLocal bFile = fileSystem->OpenFileRead( imageName );
		if( bFile == NULL )
		{
			continue;
		}

		idBinaryImage im( imageName );
		ID_TIME_T binaryFileTime = im.LoadFromGeneratedFile( bFile, FILE_NOT_FOUND_TIMESTAMP );

		if( binaryFileTime != FILE_NOT_FOUND_TIMESTAMP )
		{
			const bimageFile_t& imgHeader = im.GetFileHeader();
			const bimageImage_t& img = im.GetImageHeader( 0 );

			const byte* data = im.GetImageData( 0 );

			if( ( imgHeader.format == FMT_DXT5 || imgHeader.format == FMT_DXT1 ) && ( imgHeader.colorFormat != CFM_GREEN_ALPHA ) )
			{
				//idLib::Printf( "Exporting image '%s'\n", imageName.c_str() );

				// RB: Images that are were DXT compressed and aren't multiples of 4 were padded out before compressing
				// however the idBinaryImageData stores the original input width and height.
				// We need multiples of 4 for the decompression routines

				int	dxtWidth = 0;
				int	dxtHeight = 0;
				if( imgHeader.format == FMT_DXT5 || imgHeader.format == FMT_DXT1 )
				{
					if( ( img.width & 3 ) || ( img.height & 3 ) )
					{
						dxtWidth = ( img.width + 3 ) & ~3;
						dxtHeight = ( img.height + 3 ) & ~3;
					}
					else
					{
						dxtWidth = img.width;
						dxtHeight = img.height;
					}
				}

				idTempArray<byte> rgba( dxtWidth * dxtHeight * 4 );
				memset( rgba.Ptr(), 255, rgba.Size() );

				if( imgHeader.format == FMT_DXT1 )
				{
					idDxtDecoder dxt;
					dxt.DecompressImageDXT1( data, rgba.Ptr(), dxtWidth, dxtHeight );

					for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
					{
						rgba[i * 4 + 3] = 255;
					}
				}
				else if( imgHeader.format == FMT_DXT5 )
				{
					idDxtDecoder dxt;

					if( imgHeader.colorFormat == CFM_NORMAL_DXT5 )
					{
						// ---- TRACK J ( WP-J12c ) ----
						// DecompressNormalMapDXT5 reads red as a rotation and blue as a scale, and a packed base's level 0
						// holds red 0 and blue 15 ( a scale of 16 ): a copy of its blocks with red and blue cleared in both
						// endpoints, as the encoders leave them, so a packed and a plain base export alike and a plain one
						// exports the same bytes as before
						const int blockBytes = ( dxtWidth / 4 ) * ( dxtHeight / 4 ) * 16;
						idTempArray<byte> plain( blockBytes );
						memcpy( plain.Ptr(), data, blockBytes );
						R_NormalVarianceClearRedBlue( plain.Ptr(), blockBytes );
						dxt.DecompressNormalMapDXT5( plain.Ptr(), rgba.Ptr(), dxtWidth, dxtHeight );
						// ---- END TRACK J ----

						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
					else if( imgHeader.colorFormat == CFM_YCOCG_DXT5 )
					{
						dxt.DecompressYCoCgDXT5( data, rgba.Ptr(), dxtWidth, dxtHeight );
						idColorSpace::ConvertCoCg_YToRGB( rgba.Ptr(), rgba.Ptr(), dxtWidth, dxtHeight );

						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
					else
					{
						dxt.DecompressImageDXT5( data, rgba.Ptr(), dxtWidth, dxtHeight );

						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
				}


				imageName.StripLeadingOnce( "generated/images/" );

				idStrStatic< MAX_OSPATH > exportName = "_tb/";
				exportName += imageName;
				int idx = exportName.Find( '#' );
				exportName.CapLength( idx );

				exportName.SetFileExtension( ".png" );

				if( dxtWidth != img.width || dxtHeight != img.height )
				{
					// scale DXT sized images back to the original size
					byte* scaled = R_Dropsample( rgba.Ptr(), dxtWidth, dxtHeight, img.width, img.height );

					if( img.width > 16 && img.height > 16 )
					{
						R_WritePNG( exportName, scaled, 4, img.width, img.height, "fs_basepath" );
					}
					else
					{
						exportName.SetFileExtension( ".tga" );
						R_WriteTGA( exportName, scaled, img.width, img.height, false, "fs_basepath" );
					}

					Mem_Free( scaled );
				}
				else
				{
					if( img.width > 16 && img.height > 16 )
					{
						R_WritePNG( exportName, rgba.Ptr(), 4, img.width, img.height, "fs_basepath" );
					}
					else
					{
						exportName.SetFileExtension( ".tga" );
						R_WriteTGA( exportName, rgba.Ptr(), img.width, img.height, false, "fs_basepath" );
					}
				}
				exportedHash.Add( exportStemHash, exportedNames.Append( exportStem ) );		// TRACK J ( Neon 3 )
			}
		}

		totalImagesCount++;
	}
	fileSystem->FreeFileList( files );

	int	totalEnd = Sys_Milliseconds();

	common->Printf( "----------------------------\n" );
	common->Printf( "Exported and decompressed %d images in %5.1f minutes.\n", totalImagesCount, ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );
	// TRACK J ( the reviews of 2026-12-01, Neon 3 )
	common->Printf( "%d pictures written ( image_mipFilter %d's files first ); skipped as a picture written already: %d files of the other mode, %d of the same mode ( another use or coverage threshold )\n", exportedNames.Num(), exportMode1 ? 1 : 0, otherModeSkipped, sameModeSkipped );
}



void idDeclManagerLocal::ExportModelsToTrenchBroom_f( const idCmdArgs& args )
{
	extern idCVar postLoadExportModels;
	postLoadExportModels.SetBool( true );

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	int totalModelsCount = 0;
	int totalEntitiesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "generated", ".blwo|.base|.bmd5mesh", true, true );

	// the models FGD and the entityDefs it describes are written together, so both must open
	idStr fgdFileName;
	fgdFileName.Format( "_tb/fgd/DOOM-3-models.fgd" );
	idFileLocal fgdFile( fileSystem->OpenFileWrite( fgdFileName, "fs_basepath" ) );

	idStr defFileName;
	defFileName.Format( "def/_tb_models.def" );
	idFileLocal defFile( fileSystem->OpenFileWrite( defFileName, "fs_basepath" ) );

	if( fgdFile == NULL || defFile == NULL )
	{
		common->Warning( "Failed to write %s or %s", fgdFileName.c_str(), defFileName.c_str() );

		fileSystem->FreeFileList( files );
		com_editors &= ~EDITOR_EXPORTDEFS;
		postLoadExportModels.SetBool( false );
		return;
	}

	// FGD header
	fgdFile->Printf( "// DOOM 3 BFG models definition file (.fgd) generated by %s\n\n", ENGINE_VERSION );

	fgdFile->Printf( "@SolidClass color(0 0 0) = worldspawn : \"Every map should have exactly one worldspawn.\"\n[\n" );
	fgdFile->Printf( "\tspawnclass(string) readonly : \"\" : \"idWorldspawn\"\n" );
	fgdFile->Printf( "]\n\n" );

	fgdFile->Printf( "@SolidClass color(0 127 204) = func_static : \"A brush model that just sits there, doing nothing.  Can be used for conditional walls and models. When triggered, toggles between visible and hidden (see hide). Entity is non-solid when hidden.\"\n[\n" );
	FGD_WriteLinkProperties( fgdFile, false, false );
	fgdFile->Printf( "\tspawnclass(string) readonly : \"\" : \"idStaticEntity\"\n" );
	fgdFile->Printf( "\tsolid(choices) : \"whether the object should be solid or not.\" : 1%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tnoclipmodel(choices) : \"0 by default. Sets whether or not to generate a collision model for an ASE/LWO func_static at level load. (Set to 1 for stuff the player can't interact with. This will save memory.)\" : 0%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\thide(choices) : \"whether the object should be visible when spawned. you need to set a value for triggering on/off to work\"%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tgui_noninteractive(choices) : \"any gui attached will not be interactive\"%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tinline(choices) : \"If true, turn the model into map geometry at dmap time\"%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tangles(string) : \"\" : \"0 0 0\"\n" );
	fgdFile->Printf( "\tgui(string) : \"gui attached to this static, gui2 and gui3 also work\"\n" );
	fgdFile->Printf( "\tgui_demonic(string) : \"demonic gui attached to this statit, gui_demonic2 and gui_demonic3 also work\"\n]\n\n" );

	// the size matches misc_model's editor_mins/maxs in def/_tb_helpers.def
	fgdFile->Printf( "@PointClass base(func_static) color(0 127 204) size(-8 -8 0, 8 8 16) model({{\n\tproxymodel -> { \"path\": proxymodel },\n\t{ \"path\": model }\n}}) = misc_model : \"Just a model\"\n[\n" );
	FGD_WriteLinkProperties( fgdFile, false, false );
	fgdFile->Printf( "\tangles(string) : \"\" : \"0 0 0\"\n" );
	fgdFile->Printf( "\tmodel(string) : \"Model Selection (ex mapobjects/model.obj)\"\n" );
	fgdFile->Printf( "\tproxymodel(string) : \"A proxy model in OBJ file format automatically set by RBDoom so it can be displayed in TrenchBroom\"\n" );
	fgdFile->Printf( "]\n\n" );

	fgdFile->Printf( "@PointClass base(misc_model) = auto_generated_model : \"Entity definition for a specific model\" []\n\n" );

	// DEF header
	defFile->Printf( "// DOOM 3 BFG models definition file (.def) generated by %s\n\n", ENGINE_VERSION );

	idStrList emittedNames;
	idHashIndex emittedHash;

	for( int f = 0; f < files->GetList().Num(); f++ )
	{
		totalModelsCount++;

		idStr modelName = files->GetList()[ f ];
		modelName.StripLeadingOnce( "generated/rendermodels/" );

		idStr ext;
		modelName.ExtractFileExtension( ext );

		bool dynamicModel = false;

		if( ext.Icmp( "blwo" ) == 0 )
		{
			modelName.SetFileExtension( "lwo" );
		}

		if( ext.Icmp( "base" ) == 0 )
		{
			modelName.SetFileExtension( "ase" );
		}

		if( ext.Icmp( "bdae" ) == 0 )
		{
			modelName.SetFileExtension( "dae" );
		}

		if( ext.Icmp( "bmd5mesh" ) == 0 )
		{
			modelName.SetFileExtension( "md5mesh" );
			dynamicModel = true;
		}

		// skip TB specific helper models
		if( idStr::Icmpn( modelName, "_tb", 3 ) == 0 )
		{
			continue;
		}

		idStrStatic< MAX_OSPATH > entityName;
		{
			idStr entityPath = modelName;
			/*
			if( idStr::Icmpn( entityPath, "models/mapobjects", 17 ) == 0 )
			{
				entityPath.StripLeadingOnce( "models/mapobjects" );

				entityName = "mob";
				entityName.AppendPath( entityPath );
			}
			else
			*/
			{
				entityPath.StripLeadingOnce( "models" );

				entityName = "genmodel";
				entityName.AppendPath( entityPath );
			}

			entityName.BackSlashesToSlashes();
			entityName.ReplaceChar( '/', '_' );
			entityName.ReplaceChar( '(', '_' );
			entityName.ReplaceChar( ')', '_' );
			entityName.StripFileExtension();

			// MakeNameCanonical cuts a decl name at its last '.', so a dotted directory would alias two entityDefs
			entityName.ReplaceChar( '.', '_' );
		}

		// two source models can flatten to the same name; keep the first: the decl manager ignores a second
		// entityDef of a name, TrenchBroom would keep the last and warn. Checked before FindModel, so the
		// skipped model is not loaded and cannot overwrite the kept one's _tb/*.obj of the same stem.
		const int nameKey = emittedHash.GenerateKey( entityName.c_str(), false );
		bool duplicate = false;
		for( int i = emittedHash.First( nameKey ); i != -1; i = emittedHash.Next( i ) )
		{
			if( emittedNames[ i ].Icmp( entityName ) == 0 )
			{
				duplicate = true;
				break;
			}
		}

		if( duplicate )
		{
			idLib::Printf( "Skipping model '%s', entity '%s' was already written\n", modelName.c_str(), entityName.c_str() );
			continue;
		}

		idLib::Printf( "Exporting model '%s'\n", modelName.c_str() );

		// make an OBJ version of the model for TrenchBroom
		idRenderModel* renderModel = renderModelManager->FindModel( modelName );

#if 0
		if( idStr::Icmpn( modelName, "models/mapobjects", 17 ) != 0 )
		{
			continue;
		}
#endif

		if( idStr::Icmpn( modelName, "models/items", 12 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/particles", 16 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/weapons", 14 ) == 0 )
		{
			continue;
		}

		idBounds bounds = renderModel->Bounds();
		bounds[0].Snap();
		bounds[1].Snap();

		// put model as mapobject into the models FGD
		if( !renderModel->IsDefaultModel() && bounds.GetVolume() > 0 && bounds.GetRadius() < 1400 )
		{
			idStrStatic< MAX_OSPATH > originalModelFileName;
			originalModelFileName = modelName;

			idStrStatic< MAX_OSPATH > exportedModelFileName;
			exportedModelFileName = "_tb/";
			exportedModelFileName.AppendPath( modelName );
			exportedModelFileName.SetFileExtension( ".obj" );

			const idStr fgdModelFileName = FGD_CleanString( exportedModelFileName );

			fgdFile->Printf( "@PointClass " );

#if 0
			if( bounds.GetVolume() > 0 )
			{
				fgdFile->Printf( "size(%i %i %i, %i %i %i) ",
								 int( bounds[0].x ), int( bounds[0].y ), int( bounds[0].z ),
								 int( bounds[1].x ), int( bounds[1].y ), int( bounds[1].z ) );
			}
//#else
			//fgdFile->Printf( "size(-8 -8 0, 8 8 16) " );
#endif

			fgdFile->Printf( "base(auto_generated_model) model({ \"path\": \"%s\" }) = %s : \"Display entity\"\n[\n", fgdModelFileName.c_str(), entityName.c_str() );
			//fgdFile->Printf( "[\n\t angles(string) : \"\" : \"0 0 0\"\n]\n\n");
			fgdFile->Printf( "\tproxymodel(string) : \"\" : \"%s\"\n", fgdModelFileName.c_str() );
			fgdFile->Printf( "\tmodel(string) : \"\" : \"%s\"\n", FGD_CleanString( originalModelFileName ).c_str() );
			fgdFile->Printf( "]\n\n", exportedModelFileName.c_str() );


			// write .def file for Doom
			//defFile->Printf( "base(auto_generated_model) model({ \"path\": \"%s\" }) = %s : \"Display entity\"\n[\n", exportedModelFileName.c_str(), entityName.c_str() );

			defFile->Printf( "entityDef %s\n{\n", entityName.c_str() );
			defFile->Printf( "\t \"inherit\"        \"misc_model\"\n" );
			defFile->Printf( "\t \"proxymodel\"     \"%s\"\n", exportedModelFileName.c_str() );
			defFile->Printf( "\t \"model\"          \"%s\"\n", originalModelFileName.c_str() );
#if 0
			if( bounds.GetVolume() > 0 )
			{
				defFile->Printf( "\t \"editor_mins\"     \"%i %i %i\"\n", int( bounds[0].x ), int( bounds[0].y ), int( bounds[0].z ) );
				defFile->Printf( "\t \"editor_maxs\"     \"%i %i %i\"\n", int( bounds[1].x ), int( bounds[1].y ), int( bounds[1].z ) );
			}
#endif
			defFile->Printf( "}\n\n", exportedModelFileName.c_str() );

			// only a written entity claims its name
			emittedHash.Add( nameKey, emittedNames.Append( entityName ) );
			totalEntitiesCount++;
		}


	}
	fileSystem->FreeFileList( files );

	com_editors &= ~EDITOR_EXPORTDEFS;
	postLoadExportModels.SetBool( false );

	fgdFile->Flush();

	common->Printf( "\nFGD written to %s\n", fgdFileName.c_str() );
	common->Printf( "----------------------------\n" );
	common->Printf( "Wrote %d Entities.\n", totalEntitiesCount );
	common->Printf( "Wrote %d Models.\n", totalModelsCount );

	common->FatalError( "Exporting successful, need to restart manually" );
}


static idMapBrush* MakeUnitBrush( const idVec3& origin, const idVec3& scale, bool border )
{
	/*
	TrenchBroom

	// brush 0
	{
	( -1 -64 -16 ) ( -1 -63 -16 ) ( -1 -64 -15 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( -64 -1 -16 ) ( -64 -1 -15 ) ( -63 -1 -16 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( -64 -64 -1 ) ( -63 -64 -1 ) ( -64 -63 -1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
	( 64 64 1 ) ( 64 65 1 ) ( 65 64 1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
	( 64 1 16 ) ( 65 1 16 ) ( 64 1 17 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( 1 64 16 ) ( 1 64 17 ) ( 1 65 16 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	}
	*/

	const char* tbUnitBrush = R"(
( -1 -64 -16 ) ( -1 -63 -16 ) ( -1 -64 -15 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( -64 -1 -16 ) ( -64 -1 -15 ) ( -63 -1 -16 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( -64 -64 -1 ) ( -63 -64 -1 ) ( -64 -63 -1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 64 64 1 ) ( 64 65 1 ) ( 65 64 1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 64 1 16 ) ( 65 1 16 ) ( 64 1 17 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 1 64 16 ) ( 1 64 17 ) ( 1 65 16 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
}
}
)";

	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );

	src.LoadMemory( tbUnitBrush, strlen( tbUnitBrush), "DoomEdit Brush" );
	idMapBrush* brush = idMapBrush::ParseValve220( src, origin );

	idMat3 axis;
	axis.Identity();

	// unit brush is not really a unit brush but 2, 2, 2
	axis[0][0] = scale.x * 0.5f;
	axis[1][1] = scale.y * 0.5f;
	axis[2][2] = scale.z * 0.5f;

	idMat4 transform( axis, origin );

	for( int i = 0; i < brush->GetNumSides(); i++ )
	{
		auto side = brush->GetSide( i );

		if( border )
		{
			side->SetMaterial( "textures/decals/achtung" );
		}

		side->planepts[0] *= transform;
		side->planepts[1] *= transform;
		side->planepts[2] *= transform;
		side->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: the transformed float points are the side's points
	}

	return brush;
}

static idMapBrush* MakeCharBrush( const idVec3& brushOrigin, const idVec3& uvOrigin, int ch )
{

	const char* tbLetterBrush = R"(
( 0 -1 7 ) ( 0 0 7 ) ( 0 -1 8 ) common/nodraw [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 0 -1 7 ) ( 0 -1 8 ) ( 1 -1 7 ) decals/alphabet6 [ 1 0 0 64 ] [ 0 0 -1 -224 ] 0 0.25 0.25
( 0 -1 0 ) ( 1 -1 0 ) ( 0 0 0 ) common/nodraw [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 11 0 8 ) ( 11 1 8 ) ( 12 0 8 ) common/nodraw [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 11 0 8 ) ( 12 0 8 ) ( 11 0 9 ) common/nodraw [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 8 0 8 ) ( 8 0 9 ) ( 8 1 8 ) common/nodraw [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
}
}
)";

	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );

	src.LoadMemory( tbLetterBrush, strlen( tbLetterBrush), "DoomEdit Brush" );
	idMapBrush* brush = idMapBrush::ParseValve220( src, brushOrigin );

	for( int i = 0; i < brush->GetNumSides(); i++ )
	{
		auto side = brush->GetSide( i );

		side->planepts[0] += brushOrigin;
		side->planepts[1] += brushOrigin;
		side->planepts[2] += brushOrigin;
		side->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: the moved float points are the side's points
	}

	// letter coordinates in the texture
	int row = 0;
	int col = 0;

	ch &= 255;

	if( ch >= 'A' && ch <= 'Z' )
	{
		ch -= 'A';

		col = ch & 7;
		row = ch / 8;
	}
	else if( ch >= 'a' && ch <= 'z' )
	{
		ch = ch - 'a' + 3;

		col = ch & 7;
		row = ch & 7;
	}

	// base offset moves from world to local coords
	// brush is 8x1x8 but due to scaling texcoords are shifted by 32
	idVec2i baseOffset;
	baseOffset.x = -uvOrigin.x * 4;
	baseOffset.y = -uvOrigin.z * 4 + 32;

	auto side = brush->GetSide( 1 );
	side->texValve[ 0 ][ 3 ] = baseOffset.x + col * 32;
	side->texValve[ 1 ][ 3 ] = baseOffset.y + row * 32;

	return brush;
}


idMapEntity*  MakeNamePlateFuncStatic( idMapFile* mapFile, float x, float y, float topHeight, const idStr& origTitle )
{
	idMapEntity* mapEnt = new( TAG_SYSTEM ) idMapEntity();
	mapFile->AddEntity( mapEnt );

	idStrStatic< MAX_OSPATH > entityName;
	entityName.Format( "info_board_%d", mapFile->GetNumEntities() );

	mapEnt->epairs.Set( "classname", "func_static" );
	mapEnt->epairs.Set( "name", entityName );
	mapEnt->epairs.Set( "model", entityName );


#if 1
	// add folder name as brushes
	idStr title = origTitle;
	title.ToUpper();

	int numSlashes = 0;
	int wordLen = 0;
	for( int i = 0; i < title.Length(); i++ )
	{
		//float x = categoryPositions[ c ].x + category->modelGroupPositions[ g ].x;
		//float y = -categoryPositions[ c ].y - category->modelGroupPositions[ g ].y;// - group->totalSize.y;

		idVec3 brushOrigin;
		brushOrigin.x = x + wordLen * 8;
		brushOrigin.y = y;
		brushOrigin.z = topHeight - numSlashes * 8;

		idVec3 uvOrigin;
		uvOrigin.x = x + wordLen * 8;
		uvOrigin.y = y;
		uvOrigin.z = topHeight + numSlashes * 8;

		wordLen++;
		if( title[ i ] == '/' )
		{
			numSlashes++;
			wordLen = 0;
			continue;
		}

		idMapBrush* ch = MakeCharBrush( brushOrigin, uvOrigin, title[ i ] );
		mapEnt->AddPrimitive( ch );
	}
#else
	idVec3 origin;
	origin.x = outputPositions[ g ].x + group->totalSize.x * 0.5;
	origin.y = outputPositions[ g ].y;
	origin.z = 128;

	mapEnt->epairs.Set( "classname", "misc_model" );
	mapEnt->epairs.Set( "model", "_tb/models/mapobjects/signs/ceilingsign/ceilingsign.obj" );
	mapEnt->epairs.Set( "gui", "guis/signs/directional.gui" );
	mapEnt->epairs.Set( "gui_parm1", group->folder );
#endif

	return mapEnt;
}


struct EntityInfo_t
{
	idBounds		bounds;
	idMapEntity*	entity;
	idVec2i			packedPos;
};

// leaf node that actually contains model files
struct ModelsGroup_t
{
	idStrStatic< MAX_OSPATH >			path;			// e.g. models/mapobjects/doors/jumbodoor/
	idList<EntityInfo_t*, TAG_SYSTEM>	entityList;		// model files in that folder
	idVec2i								totalSize;
};

// higher level folder node
struct Category_t
{
	Category_t( const char* name )
	{
		tagNames.AddUnique( name );
		totalSize.x = 0;
		totalSize.y = 0;
	}

	// data
	idStrList							tagNames;		// e.g. hell, delta, cpu
	idList<ModelsGroup_t*, TAG_SYSTEM>	modelGroups;
	idList<idVec2i>						modelGroupPositions;
	idVec2i								totalSize;

	// tree
	//idList<Category_t*, TAG_SYSTEM>		subFolders;
};

void RectAllocator( const idList<idVec2i>& inputSizes, idList<idVec2i>& outputPositions, idVec2i& totalSize, const int START_MAX = 16384, const int imageMax = -1 );
float RectPackingFraction( const idList<idVec2i>& inputSizes, const idVec2i totalSize );

void RectAllocatorBinPack2D( const idList<idVec2i>& inputSizes, const idStrList& inputNames, idList<idVec2i>& outputPositions, idVec2i& totalSize, const int START_MAX );


// uses BFG Rectangle Atlas packer to pack models in 3D
void idDeclManagerLocal::MakeZooMapForModels_f( const idCmdArgs& args )
{
	int totalModelsCount = 0;
	int totalEntitiesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "generated", ".blwo|.base|.bglb|.bobj|.bmd5mesh", true, true );

	idStr mapName( "maps/zoomaps/zoo_models.map" );
	idMapFile mapFile;

	idMapEntity* worldspawn = new( TAG_SYSTEM ) idMapEntity();
	mapFile.AddEntity( worldspawn );
	worldspawn->epairs.Set( "classname", "worldspawn" );

	idStrList ignoreList;

	// non modular models, should probably a .cfg or .ini defined by an artist
	ignoreList.AddUnique( "models/mapobjects/alphalabs3/vagary/vagary_webs" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_1" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_2a" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_6" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_7" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves2_" );
	ignoreList.AddUnique( "models/mapobjects/caves/cav_corns" );
	ignoreList.AddUnique( "models/mapobjects/com/com_underground1" );
	ignoreList.AddUnique( "models/mapobjects/cpu/cpu_hell2" );
	ignoreList.AddUnique( "models/mapobjects/cpu/cpu_hell3" );
	ignoreList.AddUnique( "models/mapobjects/cpu/cpu_hell4" );
	ignoreList.AddUnique( "models/mapobjects/cpu/sab_lightning1" );
	ignoreList.AddUnique( "_clip" );
	ignoreList.AddUnique( "models/mapobjects/delta3/hellgoo_door1/hellgoo_door1" );
	ignoreList.AddUnique( "models/mapobjects/delta3/hellgoo_elev2/hellgoo_elev2" );
	ignoreList.AddUnique( "models/mapobjects/deltax/hall_hellgrowth" );
	ignoreList.AddUnique( "models/mapobjects/deltax/room1_hellgrowth" );
	ignoreList.AddUnique( "models/mapobjects/erebus/berzerker_hellgoo_2" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus2_puzzle_cavea_lo" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus4_cave" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_cave2_puzzle_cave2" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_cave2_room1" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_cave2_room2" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_lounge_ceiling" );
	ignoreList.AddUnique( "models/mapobjects/erebus/mp_hellshaft" );
	ignoreList.AddUnique( "models/mapobjects/exis/exis_terrain" );
	ignoreList.AddUnique( "models/mapobjects/exis/existel_railing" );
	ignoreList.AddUnique( "models/mapobjects/hangar/hangar1tower" );
	ignoreList.AddUnique( "models/mapobjects/hangar/pillar1" );
	ignoreList.AddUnique( "models/mapobjects/hell/delta5/doora/eyeskin_b" );
	ignoreList.AddUnique( "models/mapobjects/hell/delta5/doorb/hornskin" );
	ignoreList.AddUnique( "models/mapobjects/hell/doom3ex/phobos/d3ex_goo_1a" );
	ignoreList.AddUnique( "models/mapobjects/hell/maggotroom/worm" );
	ignoreList.AddUnique( "models/mapobjects/hell/site3/fleshtube1/fleshtube_01" );
	ignoreList.AddUnique( "models/mapobjects/hell/site3/landscapesradar/canyona" );
	ignoreList.AddUnique( "models/mapobjects/hell/site3/birthhole" );
	ignoreList.AddUnique( "models/mapobjects/hell/guardian_lightning2" );
	ignoreList.AddUnique( "models/mapobjects/hell/hellhalldown3" );
	ignoreList.AddUnique( "models/mapobjects/hell/mancroomfloor" );
	ignoreList.AddUnique( "models/mapobjects/hell/vagarycave" );
	ignoreList.AddUnique( "models/mapobjects/hell/vagarycavehall" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_brokensteps" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_brokenwall" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_hallcorner" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_rock" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_staircave2" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_temple_rubble" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_cave" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_coffinbricks2" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_crushstairs" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_firstroom" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_secondroom" );
	ignoreList.AddUnique( "models/mapobjects/mc_underground/outside/mc_ug_out3" );
	ignoreList.AddUnique( "models/mapobjects/phobos/berg_lightning_fx" );
	ignoreList.AddUnique( "models/mapobjects/phobos/phobos1_brockerybeef" );
	ignoreList.AddUnique( "models/mapobjects/phobos/phobos_cave" );
	ignoreList.AddUnique( "models/mapobjects/recycle/skybridge/skybridge_clip" );
	ignoreList.AddUnique( "models/mapobjects/recycle/mancubusroom" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1bigfloor" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1cave1" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1sfloor" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1sfloorgoop" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1tunnel1" );
	ignoreList.AddUnique( "models/mapobjects/ruins/ruin_wire" );
	ignoreList.AddUnique( "models/mapobjects/site/site3_exitpit" );
	ignoreList.AddUnique( "models/mapobjects/site/site3_tunnel" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1ceiling1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1floor" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1hall1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1hall1ceiling" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1hall" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1lasthall" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellcaves_1ahall" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellcaves_" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellcaveshole1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellhalldown2" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hornramp2" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell2" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell3" );
	ignoreList.AddUnique( "models/mapobjects/hell/pillar/pillar_hellrock_a" );
	ignoreList.AddUnique( "models/mapobjects/hell/pillar/pillar_hellrock_b" );
	ignoreList.AddUnique( "models/mapobjects/hell/pillar/pillar_hellrock_c" );
	ignoreList.AddUnique( "models/mapobjects/ruins/pillarbroke" );
	ignoreList.AddUnique( "models/mapobjects/delta3/teleporter_warpfx/betrugger_lightning" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell_smoke" );
	ignoreList.AddUnique( "models/mapobjects/phobos/bridge/bridge_roof_1" );
	ignoreList.AddUnique( "models/mapobjects/phobos/bridge/bridge_wall_1" );
	ignoreList.AddUnique( "models/mapobjects/phobos/bridge/bridge_wall_2" );

	// TODO generate these procedurally
	idList<Category_t*> categories;
	categories.Append( new Category_t( "nocategory" ) ); // collect here that doesn't fit
	categories.Append( new Category_t( "delta" ) );
	categories.Append( new Category_t( "erebus" ) );
	categories.Append( new Category_t( "phobos" ) );
	categories.Append( new Category_t( "cpu" ) );

	auto hellCat = new Category_t( "hell" );
	hellCat->tagNames.AddUnique( "goo" );
	hellCat->tagNames.AddUnique( "steve_temp" );
	categories.Append( hellCat );
	categories.Append( new Category_t( "caves" ) );
	categories.Append( new Category_t( "ruins" ) );

	categories.Append( new Category_t( "door" ) );
	categories.Append( new Category_t( "outside" ) );
	
	auto teleCat = new Category_t( "teleporter" );
	teleCat->tagNames.AddUnique( "tele" );
	categories.Append( teleCat );

	auto liftCat = new Category_t( "elevator" );
	liftCat->tagNames.AddUnique( "lift" );
	categories.Append( liftCat );

	categories.Append( new Category_t( "railing" ) );
	categories.Append( new Category_t( "pipe" ) );
	categories.Append( new Category_t( "ladder" ) );
	


	// collect all folders that actually contain models and sort them into categories

	idHashTable<ModelsGroup_t*> entitiesPerFolder;

	for( int f = 0; f < files->GetList().Num() /*&& totalEntitiesCount < 100*/; f++ )
	{
		totalModelsCount++;

		idStr modelName = files->GetList()[ f ];
		modelName.StripLeadingOnce( "generated/rendermodels/" );

		idStr ext;
		modelName.ExtractFileExtension( ext );

		bool dynamicModel = false;

		if( ext.Icmp( "blwo" ) == 0 )
		{
			modelName.SetFileExtension( "lwo" );
		}

		if( ext.Icmp( "base" ) == 0 )
		{
			modelName.SetFileExtension( "ase" );
		}

		if( ext.Icmp( "bglb" ) == 0 )
		{
			modelName.SetFileExtension( "glb" );
		}

		if( ext.Icmp( "bobj" ) == 0 )
		{
			modelName.SetFileExtension( "obj" );
		}

		if( ext.Icmp( "bmd5mesh" ) == 0 )
		{
			modelName.SetFileExtension( "md5mesh" );
			dynamicModel = true;
		}

		// skip TB specific helper models
		if( idStr::Icmpn( modelName, "_tb", 3 ) == 0 )
		{
			continue;
		}

		idRenderModel* renderModel = renderModelManager->FindModel( modelName );

		// skip non modular models
		bool ignore = false;
		for( int i = 0; i < ignoreList.Num(); i++ )
		{
			const char* ignoreStr = ignoreList[ i ].c_str();
			if( modelName.Find( ignoreStr ) != -1 )
			{
				ignore = true;
				break;
			}
		}

		if( ignore )
		{
			continue;
		}

#if 1
		// discard everything that is not a mapobjects model
		if( idStr::Icmpn( modelName, "models/mapobjects", 17 ) != 0 )
		{
			continue;
		}
#endif
	
		/*
		if( idStr::Icmpn( modelName, "models/mapobjects/caves", 23 ) == 0 )
		{
			continue;
		}
		*/

		if( idStr::Icmpn( modelName, "models/items", 12 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/particles", 16 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/weapons", 14 ) == 0 )
		{
			continue;
		}

		idStr directory = modelName;
		directory.StripFilename();

		// find models group or create it
		ModelsGroup_t** groupptrptr = nullptr;
		ModelsGroup_t* group = nullptr;
		if( !entitiesPerFolder.Get( directory, &groupptrptr ) )
		{
			group = new( TAG_SYSTEM ) ModelsGroup_t;
			group->path = directory;

			entitiesPerFolder.Set( directory, group );
		}
		else
		{
			group = *groupptrptr;
		}

		idBounds bounds = renderModel->Bounds();

		// put model as mapobject into the models FGD
		if( !renderModel->IsDefaultModel() && bounds.GetVolume() > 0 && bounds.GetRadius() < 1400 )
		{
			idMapEntity* mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile.AddEntity( mapEnt );

			idStrStatic< MAX_OSPATH > entityName;
			entityName.Format( "misc_model_%d", mapFile.GetNumEntities() );

			mapEnt->epairs.Set( "classname", "misc_model" );
			mapEnt->epairs.Set( "name", entityName );
			
			// .glb models are the fastest to load into TrenchBroom so skip proxymodel
			if( ext.Icmp( "bglb" ) != 0 )
			{
				// build TB compatible model name
				idStrStatic< MAX_OSPATH > exportedModelFileName;
				exportedModelFileName = "_tb/";
				exportedModelFileName.AppendPath( modelName );
				exportedModelFileName.SetFileExtension( ".obj" );

				mapEnt->epairs.Set( "proxymodel", exportedModelFileName );
			}
			
			mapEnt->epairs.Set( "model", modelName );

			EntityInfo_t* entInfo = new( TAG_SYSTEM ) EntityInfo_t;
			entInfo->bounds = bounds;
			entInfo->entity = mapEnt;

			group->entityList.Append( entInfo );

			totalEntitiesCount++;
		}
	}
	fileSystem->FreeFileList( files );


	// BinPack2D is better, more efficient and can with all really big models but looks worse than the simple rectangle packer
	const bool useBinpack2D = false;

	// pack models by 2D AABB inside of a folder
	for( int g = 0; g < entitiesPerFolder.Num(); g++ )
	{
		ModelsGroup_t* group = *entitiesPerFolder.GetIndex( g );

		idList<idVec2i>	inputSizes;
		idStrList		inputNames;
		inputSizes.SetNum( group->entityList.Num() );
		for( int e = 0; e < group->entityList.Num(); e++ )
		{
			EntityInfo_t* entInfo = group->entityList[ e ];

			idBounds& b = entInfo->bounds;
			const int offset = 64;
			idVec2i allocSize( ( b[1][0] - b[0][0] ) + offset, ( b[1][1] - b[0][1] ) + offset );

			//idLib::Printf( "model size %ix%i in '%s'\n", allocSize.x, allocSize.y, group->folder.c_str() );

			inputSizes[ e ] = allocSize;
			inputNames.Append( entInfo->entity->epairs.GetString( "model" ) );
		}

		idList<idVec2i>	outputPositions;
		idVec2i	totalSize;

		if( useBinpack2D )
		{
			RectAllocatorBinPack2D( inputSizes, inputNames, outputPositions, totalSize, 1 << 17 );
		}
		else
		{
			RectAllocator( inputSizes, outputPositions, totalSize, 1 << 14 );
		}

		group->totalSize = totalSize;

		for( int e = 0; e < group->entityList.Num(); e++ )
		{
			EntityInfo_t* entInfo = group->entityList[ e ];

			entInfo->packedPos = outputPositions[ e ];
		}
	}

	// assign model folders to categories
	for( int g = 0; g < entitiesPerFolder.Num(); g++ )
	{
		ModelsGroup_t* group = *entitiesPerFolder.GetIndex( g );

		bool inserted = false;
		for( int i = 1; i < categories.Num(); i++ )
		{
			Category_t* category = categories[ i ];

			for( int j = 0; j < category->tagNames.Num(); j++ )
			{
				if( group->path.Find( category->tagNames[ j ], false ) != -1 )
				{
					category->modelGroups.Append( group );
					inserted = true;
					break;
				}
			}
		}

		if( !inserted )
		{
			categories[ 0 ]->modelGroups.Append( group );
		}
	}

	// pack folders in categories
	for( int i = 0; i < categories.Num(); i++ )
	{
		Category_t* category = categories[ i ];
		
		idList<idVec2i>	inputSizes;
		inputSizes.SetNum( category->modelGroups.Num() );
		idStrList		inputNames;

		for( int g = 0; g < category->modelGroups.Num(); g++ )
		{
			ModelsGroup_t* group = category->modelGroups[ g ];

			const int offset = 256;
			idVec2i allocSize( group->totalSize.x + offset, group->totalSize.y + offset );

			//idLib::Printf( "folder '%s' size %ix%i\n", group->path.c_str(), allocSize.x, allocSize.y );

			inputSizes[ g ] = allocSize;
			inputNames.Append( group->path );
		}
		
		idVec2i	totalSize;

		if( useBinpack2D )
		{
			RectAllocatorBinPack2D( inputSizes, inputNames, category->modelGroupPositions, totalSize, 1 << 17 );
		}
		else
		{
			RectAllocator( inputSizes, category->modelGroupPositions, totalSize, 1 << 14 );
		}

		category->totalSize = totalSize;
	}

	// pack categories
	idList<idVec2i>	inputSizes;
	inputSizes.SetNum( categories.Num() );
	idStrList		inputNames;

	for( int i = 0; i < categories.Num(); i++ )
	{
		inputNames.Append( categories[ i ]->tagNames[ 0 ] );
	}

	idList<idVec2i> categoryPositions;
	idVec2i	totalSize;

	for( int i = 0; i < categories.Num(); i++ )
	{
		Category_t* category = categories[ i ];
		
		const int offset = 256;
		idVec2i allocSize( category->totalSize.x + offset, category->totalSize.y + offset );

		idLib::Printf( "category '%s' size %ix%i\n", category->tagNames[ 0 ].c_str(), allocSize.x, allocSize.y );

		inputSizes[ i ] = allocSize;

		// smart allocator
		if( useBinpack2D )
		{
			RectAllocatorBinPack2D( inputSizes, inputNames, categoryPositions, totalSize, 1 << 17 );
		}
		else
		{
			RectAllocator( inputSizes, categoryPositions, totalSize, 1 << 14 );
		}
	}

	// place entities inside packed folders
	for( int c = 0; c < categories.Num(); c++ )
	{
		Category_t* category = categories[ c ];
		
		const int fontGridHeight = 128;

		float catHeight = 0;

		for( int g = 0; g < category->modelGroups.Num(); g++ )
		{
			ModelsGroup_t* group = category->modelGroups[ g ];

			// calculate top height of the entities in this group
			// so we can place a name plate above the group
			float topHeight = 0;

			for( int e = 0; e < group->entityList.Num(); e++ )
			{
				EntityInfo_t* entInfo = group->entityList[ e ];

				if( entInfo->bounds[1].z > topHeight )
				{
					topHeight = entInfo->bounds[1].z;
				}
			}

			topHeight += 128;
			topHeight = idMath::Floor( topHeight / fontGridHeight ) * fontGridHeight;

			if( topHeight > catHeight )
			{
				catHeight = topHeight;
			}

			float x = categoryPositions[ c ].x + category->modelGroupPositions[ g ].x + group->totalSize.x * 0.5f;
			float y = -categoryPositions[ c ].y - category->modelGroupPositions[ g ].y - group->totalSize.y;

			//idMapEntity* plateEnt = 
			MakeNamePlateFuncStatic( &mapFile, x, y, topHeight, group->path );

			// move entities along with the upper packed categories
			for( int e = 0; e < group->entityList.Num(); e++ )
			{
				EntityInfo_t* entInfo = group->entityList[ e ];

				idVec3 origin;
				origin.x = categoryPositions[ c ].x + category->modelGroupPositions[ g ].x + entInfo->packedPos.x -entInfo->bounds[0][0];
				origin.y = -categoryPositions[ c ].y - category->modelGroupPositions[ g ].y - entInfo->packedPos.y -entInfo->bounds[1][1];

				// place entity above 0 if it goes below
				origin.z = -entInfo->bounds[0].z + 1;

				entInfo->entity->epairs.SetVector( "origin", origin );
			}
		}

		// put a name plate above the category with its main tag
		float x = categoryPositions[ c ].x + category->totalSize.x * 0.5f;
		float y = -categoryPositions[ c ].y - category->totalSize.y * 0.5f;

		catHeight += 128;
		catHeight = idMath::Floor( catHeight / fontGridHeight ) * fontGridHeight;

		idMapEntity* plateEnt = MakeNamePlateFuncStatic( &mapFile, x, y, catHeight, category->tagNames[ 0 ] );

#if 0
		// place bottom place below
		idVec3 origin( x, y, -32 );
		idVec3 scale( category->totalSize.x, category->totalSize.y, 16 );
			
		idMapBrush* bottomPlate = MakeUnitBrush( origin, scale );
		plateEnt->AddPrimitive( bottomPlate );
#else
		// place border brushes

		// back
		float xx = x;
		float yy = y + category->totalSize.y * 0.5f;

		idVec3 origin( xx, yy, -40 );
		idVec3 scale( category->totalSize.x, 4, 16 );
			
		idMapBrush* bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );

		// front
		xx = x;
		yy = y - category->totalSize.y * 0.5f;

		origin.Set( xx, yy, -40 );
		scale.Set( category->totalSize.x, 4, 16 );
			
		bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );

		// left
		xx = x - category->totalSize.x * 0.5f;
		yy = y;

		origin.Set( xx, yy, -40 );
		scale.Set( 4, category->totalSize.y, 16 );

		bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );

		// right
		xx = x + category->totalSize.x * 0.5f;
		yy = y;

		origin.Set( xx, yy, -40 );
		scale.Set( 4, category->totalSize.y, 16 );
			
		bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );
#endif
	}

	mapFile.ConvertToValve220Format( false );

	worldspawn->epairs.Set( "_tb_textures", "textures/common;textures/editor;textures/decals;textures/rock" );
	worldspawn->epairs.Set( "_tb_def", "external:base/_tb/fgd/DOOM-3-slim.fgd" );

	// TODO add fs_game if it is set like "_tb_mod" "mod_unittests"

	mapFile.Write( mapName, ".map" );

	common->Printf( "\nZoo map written to %s\n", mapName.c_str() );
	common->Printf( "----------------------------\n" );
	common->Printf( "Found %d Models.\n", totalModelsCount );
	common->Printf( "Wrote %d Entities in %d Groups and %d Cateogories\n", totalEntitiesCount, entitiesPerFolder.Num(), categories.Num() );
}
// RB  end


#endif // #if !defined( DMAP )

/*
===================
idDeclManagerLocal::FindTypeWithoutParsing

This finds or creats the decl, but does not cause a parse.  This is only used internally.
===================
*/
idDeclLocal* idDeclManagerLocal::FindTypeWithoutParsing( declType_t type, const char* name, bool makeDefault )
{
	int typeIndex = ( int )type;
	int i, hash;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL || typeIndex >= DECL_MAX_TYPES )
	{
		common->FatalError( "idDeclManager::FindTypeWithoutParsing: bad type: %i", typeIndex );
		return NULL;
	}

	char canonicalName[MAX_STRING_CHARS];

	MakeNameCanonical( name, canonicalName, sizeof( canonicalName ) );

	// see if it already exists
	hash = hashTables[typeIndex].GenerateKey( canonicalName, false );
	for( i = hashTables[typeIndex].First( hash ); i >= 0; i = hashTables[typeIndex].Next( i ) )
	{
		if( linearLists[typeIndex][i]->name.Icmp( canonicalName ) == 0 )
		{
			// only print these when decl_show is set to 2, because it can be a lot of clutter
			if( decl_show.GetInteger() > 1 )
			{
				MediaPrint( "referencing %s %s\n", declTypes[ type ]->typeName.c_str(), name );
			}
			return linearLists[typeIndex][i];
		}
	}

	if( !makeDefault )
	{
		return NULL;
	}

	idDeclLocal* decl = new( TAG_DECL ) idDeclLocal;
	decl->self = NULL;
	decl->purgedDefault = false;
	decl->name = canonicalName;
	decl->type = type;
	decl->declState = DS_UNPARSED;
	decl->textSource = NULL;
	decl->textLength = 0;
	decl->sourceFile = &implicitDecls;
	decl->referencedThisLevel = false;
	decl->everReferenced = false;
	// SRS - initialize to false, otherwise all decls will be set to non-purgeable during Init()
	decl->parsedOutsideLevelLoad = false;	// !insideLevelLoad;

	// add it to the linear list and hash table
	decl->index = linearLists[typeIndex].Num();
	hashTables[typeIndex].Add( hash, linearLists[typeIndex].Append( decl ) );

	return decl;
}

/*
=================
idDeclManagerLocal::ConvertPDAsToStrings
=================
*/
void idDeclManagerLocal::ConvertPDAsToStrings( const idCmdArgs& args )
{

	idStr pdaStringsFileName = "temppdas/pdas.lang";
	idFileLocal file( fileSystem->OpenFileWrite( pdaStringsFileName ) );

	if( file == NULL )
	{
		idLib::Printf( "Failed to Convert PDA data to Strings.\n" );
	}

	int totalEmailCount = 0;
	int totalAudioCount = 0;
	int totalVideoCount = 0;
	idStr headEnd = "\t\"#str_%s_";
	idStr tailEnd = "\"\t\"%s\"\n";
	idStr temp;

	int count = linearLists[ DECL_PDA ].Num();
	for( int i = 0; i < count; i++ )
	{
		const idDeclPDA* decl = static_cast< const idDeclPDA* >( FindType( DECL_PDA, linearLists[ DECL_PDA ][ i ]->GetName(), false ) );

		idStr pdaBaseStrId = va( headEnd.c_str(), decl->GetName() );

		temp = va( "\n\n//////// %s PDA ////////////\n", decl->GetName() );
		file->Write( temp, temp.Length() );

		idStr pdaBase = pdaBaseStrId + "pda_%s" + tailEnd;
		// Pda Name
		temp = va( pdaBase.c_str(), "name", decl->GetPdaName() );
		file->Write( temp, temp.Length() );
		// Full Name
		temp = va( pdaBase.c_str(), "fullname", decl->GetFullName() );
		file->Write( temp, temp.Length() );
		// ID
		temp = va( pdaBase.c_str(), "id", decl->GetID() );
		file->Write( temp, temp.Length() );
		// Post
		temp = va( pdaBase.c_str(), "post", decl->GetPost() );
		file->Write( temp, temp.Length() );
		// Title
		temp = va( pdaBase.c_str(), "title", decl->GetTitle() );
		file->Write( temp, temp.Length() );
		// Security
		temp = va( pdaBase.c_str(), "security", decl->GetSecurity() );
		file->Write( temp, temp.Length() );

		int emailCount = decl->GetNumEmails();
		for( int emailIter = 0; emailIter < emailCount; emailIter++ )
		{
			const idDeclEmail* email = decl->GetEmailByIndex( emailIter );

			idStr emailBaseStrId = va( headEnd.c_str(), email->GetName() );
			idStr emailBase = emailBaseStrId + "email_%s" + tailEnd;

			file->Write( "\t//Email\n", 9 );
			// Date
			temp = va( emailBase, "date", email->GetDate() );
			file->Write( temp, temp.Length() );
			// To
			temp = va( emailBase, "to", email->GetTo() );
			file->Write( temp, temp.Length() );
			// From
			temp = va( emailBase, "from", email->GetFrom() );
			file->Write( temp, temp.Length() );
			// Subject
			temp = va( emailBase, "subject", email->GetSubject() );
			file->Write( temp, temp.Length() );
			// Body
			idStr body = email->GetBody();
			body.Replace( "\n", "\\n" );
			temp = va( emailBase, "text", body.c_str() );
			file->Write( temp, temp.Length() );

			totalEmailCount++;
		}

		int audioCount = decl->GetNumAudios();
		for( int audioIter = 0; audioIter < audioCount; audioIter++ )
		{
			const idDeclAudio* audio = decl->GetAudioByIndex( audioIter );

			idStr audioBaseStrId = va( headEnd.c_str(), audio->GetName() );
			idStr audioBase = audioBaseStrId + "audio_%s" + tailEnd;

			file->Write( "\t//Audio\n", 9 );
			// Name
			temp = va( audioBase, "name", audio->GetAudioName() );
			file->Write( temp, temp.Length() );
			// Info
			idStr info = audio->GetInfo();
			info.Replace( "\n", "\\n" );
			temp = va( audioBase, "info", info.c_str() );
			file->Write( temp, temp.Length() );

			totalAudioCount++;
		}
	}

	int infoEmailCount = linearLists[ DECL_EMAIL ].Num();
	if( infoEmailCount > 0 )
	{
		temp = "\n\n//////// PDA Info Emails ////////////\n";
		file->Write( temp, temp.Length() );
	}
	for( int i = 0; i < infoEmailCount; i++ )
	{
		const idDeclEmail* email = static_cast< const idDeclEmail* >( FindType( DECL_EMAIL, linearLists[ DECL_EMAIL ][ i ]->GetName(), false ) );

		idStr filename = email->base->GetFileName();
		if( filename.Icmp( "newpdas/info_emails.pda" ) != 0 )
		{
			continue;
		}

		idStr emailBaseStrId = va( "\t\"#str_%s_", email->GetName() );
		idStr emailBase = emailBaseStrId + "email_%s" + tailEnd;

		file->Write( "\t//Email\n", 9 );

		// Date
		temp = va( emailBase, "date", email->GetDate() );
		file->Write( temp, temp.Length() );
		// To
		temp = va( emailBase, "to", email->GetTo() );
		file->Write( temp, temp.Length() );
		// From
		temp = va( emailBase, "from", email->GetFrom() );
		file->Write( temp, temp.Length() );
		// Subject
		temp = va( emailBase, "subject", email->GetSubject() );
		file->Write( temp, temp.Length() );
		// Body
		idStr body = email->GetBody();
		body.Replace( "\n", "\\n" );
		temp = va( emailBase, "text", body.c_str() );
		file->Write( temp, temp.Length() );

		totalEmailCount++;
	}

	int videoCount = linearLists[ DECL_VIDEO ].Num();
	if( videoCount > 0 )
	{
		temp = "\n\n//////// PDA Videos ////////////\n";
		file->Write( temp, temp.Length() );
	}
	for( int i = 0; i < videoCount; i++ )
	{
		const idDeclVideo* video = static_cast< const idDeclVideo* >( FindType( DECL_VIDEO, linearLists[ DECL_VIDEO ][ i ]->GetName(), false ) );

		idStr videoBaseStrId = va( "\t\"#str_%s_", video->GetName() );
		idStr videoBase = videoBaseStrId + "video_%s" + tailEnd;

		file->Write( "\t//Video\n", 9 );

		// Name
		temp = va( videoBase, "name", video->GetVideoName() );
		file->Write( temp, temp.Length() );
		// Info
		idStr info = video->GetInfo();
		info.Replace( "\n", "\\n" );
		temp = va( videoBase, "info", info.c_str() );
		file->Write( temp, temp.Length() );

		totalVideoCount++;
	}

	file->Flush();

	idLib::Printf( "\nData written to %s\n", pdaStringsFileName.c_str() );
	idLib::Printf( "----------------------------\n" );
	idLib::Printf( "Wrote %d PDAs.\n", count );
	idLib::Printf( "Wrote %d Emails.\n", totalEmailCount );
	idLib::Printf( "Wrote %d Audio Records.\n", totalAudioCount );
	idLib::Printf( "Wrote %d Video Records.\n", totalVideoCount );
	idLib::Printf( "Please copy the results into the appropriate .lang file.\n" );
}

/*
====================================================================================

	idDeclLocal

====================================================================================
*/

/*
=================
idDeclLocal::idDeclLocal
=================
*/
idDeclLocal::idDeclLocal()
{
	name = "unnamed";
	textSource = NULL;
	textLength = 0;
	compressedLength = 0;
	sourceFile = NULL;
	sourceTextOffset = 0;
	sourceTextLength = 0;
	sourceLine = 0;
	checksum = 0;
	textCRC = 0;		//puncho - content check (P1-A3b, K45)
	type = DECL_ENTITYDEF;
	index = 0;
	declState = DS_UNPARSED;
	purgedDefault = false;
	parsedOutsideLevelLoad = false;
	referencedThisLevel = false;
	lastUseLoad = 0;
	everReferenced = false;
	redefinedInReload = false;
	nextInFile = NULL;
	definedLayer = -1;	//puncho - MP-A5 (K44)
}

/*
=================
idDeclLocal::GetName
=================
*/
const char* idDeclLocal::GetName() const
{
	return name.c_str();
}

/*
=================
idDeclLocal::GetType
=================
*/
declType_t idDeclLocal::GetType() const
{
	return type;
}

/*
=================
idDeclLocal::GetState
=================
*/
declState_t idDeclLocal::GetState() const
{
	return declState;
}

/*
=================
idDeclLocal::IsImplicit
=================
*/
bool idDeclLocal::IsImplicit() const
{
	return ( sourceFile == declManagerLocal.GetImplicitDeclFile() );
}

/*
=================
idDeclLocal::IsValid
=================
*/
bool idDeclLocal::IsValid() const
{
	return ( declState != DS_UNPARSED );
}

/*
=================
idDeclLocal::Invalidate
=================
*/
void idDeclLocal::Invalidate()
{
	declState = DS_UNPARSED;
}

/*
=================
idDeclLocal::EnsureNotPurged
=================
*/
void idDeclLocal::EnsureNotPurged()
{
	if( declState == DS_UNPARSED )
	{
		ParseLocal();
	}
}

/*
=================
idDeclLocal::Index
=================
*/
int idDeclLocal::Index() const
{
	return index;
}

/*
=================
idDeclLocal::GetLineNum
=================
*/
int idDeclLocal::GetLineNum() const
{
	return sourceLine;
}

/*
=================
idDeclLocal::GetFileName
=================
*/
const char* idDeclLocal::GetFileName() const
{
	return ( sourceFile ) ? sourceFile->fileName.c_str() : "*invalid*";
}

/*
=================
idDeclLocal::Size
=================
*/
size_t idDeclLocal::Size() const
{
	return sizeof( idDecl ) + name.Allocated();
}

/*
=================
idDeclLocal::GetText
=================
*/
void idDeclLocal::GetText( char* text ) const
{
#ifdef USE_COMPRESSED_DECLS
	HuffmanDecompressText( text, textLength, ( byte* )textSource, compressedLength );
#else
	memcpy( text, textSource, textLength + 1 );
#endif
}

/*
=================
idDeclLocal::GetTextLength
=================
*/
int idDeclLocal::GetTextLength() const
{
	return textLength;
}

//puncho start - content check (P1-A3b, K45, K38)
/*
=================
idDeclLocal::GetTextCRC
=================
*/
unsigned int idDeclLocal::GetTextCRC() const
{
	return textCRC;
}

/*
=================
idDeclLocal::GetLayer
=================
*/
int idDeclLocal::GetLayer() const
{
	return ( sourceFile != NULL ) ? sourceFile->layer : -1;
}
//puncho end

/*
=================
idDeclLocal::SetText
=================
*/
void idDeclLocal::SetText( const char* text )
{
	SetTextLocal( text, idStr::Length( text ) );
}

/*
=================
idDeclLocal::SetTextLocal
=================
*/
void idDeclLocal::SetTextLocal( const char* text, const int length )
{

	Mem_Free( textSource );

	checksum = MD5_BlockChecksum( text, length );

	//puncho start - content check (P1-A3b, K45): the content digests hash every explicit decl's text; reading this value
	// spares them a Huffman decode of every text at each load, and dropping '\r' makes CRLF and LF copies agree (K18).
	// Only the five types the digests read (idGameLocal::GetContentDigests) pay for it
	textCRC = 0;
	if( type == DECL_ENTITYDEF || type == DECL_MATERIAL || type == DECL_SKIN || type == DECL_SOUND || type == DECL_FX )
	{
		CRC32_InitChecksum( textCRC );
		CRC32_UpdateChecksumNoCR( textCRC, text, length );
		CRC32_FinishChecksum( textCRC );
	}
	//puncho end

#ifdef GET_HUFFMAN_FREQUENCIES
	for( int i = 0; i < length; i++ )
	{
		huffmanFrequencies[( ( const unsigned char* )text )[i]]++;
	}
#endif

#ifdef USE_COMPRESSED_DECLS
	int maxBytesPerCode = ( maxHuffmanBits + 7 ) >> 3;
	byte* compressed = ( byte* )_alloca( length * maxBytesPerCode );
	compressedLength = HuffmanCompressText( text, length, compressed, length * maxBytesPerCode );
	textSource = ( char* )Mem_Alloc( compressedLength, TAG_DECLTEXT );
	memcpy( textSource, compressed, compressedLength );
#else
	compressedLength = length;
	textSource = ( char* ) Mem_Alloc( length + 1, TAG_DECLTEXT );
	memcpy( textSource, text, length );
	textSource[length] = '\0';
#endif
	textLength = length;
}

/*
=================
idDeclLocal::ReplaceSourceFileText
=================
*/
bool idDeclLocal::ReplaceSourceFileText()
{
	int oldFileLength, newFileLength;
	idFile* file;

	common->Printf( "Writing \'%s\' to \'%s\'...\n", GetName(), GetFileName() );

	if( sourceFile == &declManagerLocal.implicitDecls )
	{
		common->Warning( "Can't save implicit declaration %s.", GetName() );
		return false;
	}

	// get length and allocate buffer to hold the file
	oldFileLength = sourceFile->fileSize;
	newFileLength = oldFileLength - sourceTextLength + textLength;
	idTempArray<char> buffer( Max( newFileLength, oldFileLength ) );
	memset( buffer.Ptr(), 0, buffer.Size() );

	// read original file
	if( sourceFile->fileSize )
	{

		file = fileSystem->OpenFileRead( GetFileName() );
		if( !file )
		{
			common->Warning( "Couldn't open %s for reading.", GetFileName() );
			return false;
		}

		if( file->Length() != sourceFile->fileSize || file->Timestamp() != sourceFile->timestamp )
		{
			fileSystem->CloseFile( file );
			common->Warning( "The file %s has been modified outside of the engine.", GetFileName() );
			return false;
		}

		file->Read( buffer.Ptr(), oldFileLength );
		fileSystem->CloseFile( file );

		if( MD5_BlockChecksum( buffer.Ptr(), oldFileLength ) != ( unsigned int )sourceFile->checksum )
		{
			common->Warning( "The file %s has been modified outside of the engine.", GetFileName() );
			return false;
		}
	}

	// insert new text
	char* declText = ( char* ) _alloca( textLength + 1 );
	GetText( declText );
	memmove( buffer.Ptr() + sourceTextOffset + textLength, buffer.Ptr() + sourceTextOffset + sourceTextLength, oldFileLength - sourceTextOffset - sourceTextLength );
	memcpy( buffer.Ptr() + sourceTextOffset, declText, textLength );

	// write out new file atomically via a temporary file in the same directory
	idStr tmpFileName( GetFileName() );
	tmpFileName += ".tmp";
	file = fileSystem->OpenFileWrite( tmpFileName.c_str(), "fs_basepath" );
	if( !file )
	{
		common->Warning( "Couldn't open %s for writing.", tmpFileName.c_str() );
		return false;
	}
	const int written = file->Write( buffer.Ptr(), newFileLength );
	const bool flushed = ( written == newFileLength ) && file->FlushChecked();
	fileSystem->CloseFile( file );
	if( !flushed )
	{
		fileSystem->RemoveFile( tmpFileName.c_str() );
		common->Warning( "Failed to write %s (%d of %d bytes).", GetFileName(), written, newFileLength );
		return false;
	}
	if( !fileSystem->RenameFile( tmpFileName.c_str(), GetFileName(), "fs_basepath" ) )
	{
		fileSystem->RemoveFile( tmpFileName.c_str() );
		common->Warning( "Couldn't replace %s with temporary file %s.", GetFileName(), tmpFileName.c_str() );
		return false;
	}

	// set new file size, checksum and timestamp
	sourceFile->fileSize = newFileLength;
	sourceFile->checksum = MD5_BlockChecksum( buffer.Ptr(), newFileLength );
	fileSystem->ReadFile( GetFileName(), NULL, &sourceFile->timestamp );
	sourceFile->layer = fileSystem->GetWriteLayer();	//puncho - MP-A5 (K23): the whole-file copy went to gameFolder

	// move all decls in the same file
	for( idDeclLocal* decl = sourceFile->decls; decl; decl = decl->nextInFile )
	{
		if( decl->sourceTextOffset > sourceTextOffset )
		{
			decl->sourceTextOffset += textLength - sourceTextLength;
		}
	}

	// set new size of text in source file
	sourceTextLength = textLength;

	return true;
}

/*
=================
idDeclLocal::SourceFileChanged
=================
*/
bool idDeclLocal::SourceFileChanged() const
{
	int newLength;
	ID_TIME_T newTimestamp;

	if( sourceFile->fileSize <= 0 )
	{
		return false;
	}

	newLength = fileSystem->ReadFile( GetFileName(), NULL, &newTimestamp );

	if( newLength != sourceFile->fileSize || newTimestamp != sourceFile->timestamp )
	{
		return true;
	}

	return false;
}

// RB begin
ID_TIME_T idDeclLocal::GetSourceFileTimestamp() const
{
	ID_TIME_T newTimestamp;
	int newLength = fileSystem->ReadFile( GetFileName(), NULL, &newTimestamp );

	if( newLength <= 0 )
	{
		if( sourceFile->fileSize <= 0 )
		{
			return FILE_NOT_FOUND_TIMESTAMP;
		}
	}

	return newTimestamp;
}
// RB end

/*
=================
idDeclLocal::MakeDefault
=================
*/
void idDeclLocal::MakeDefault()
{
	static int recursionLevel;
	const char* defaultText;

	declManagerLocal.MediaPrint( "DEFAULTED\n" );
	declState = DS_DEFAULTED;

	AllocateSelf();

	defaultText = self->DefaultDefinition();

	// a parse error inside a DefaultDefinition() string could
	// cause an infinite loop, but normal default definitions could
	// still reference other default definitions, so we can't
	// just dump out on the first recursion
	if( ++recursionLevel > 100 )
	{
		common->FatalError( "idDecl::MakeDefault: bad DefaultDefinition(): %s", defaultText );
	}

	// always free data before parsing
	self->FreeData();

	// parse
	self->Parse( defaultText, strlen( defaultText ), false );

	// we could still eventually hit the recursion if we have enough Error() calls inside Parse...
	--recursionLevel;
}

/*
=================
idDeclLocal::SetDefaultText
=================
*/
bool idDeclLocal::SetDefaultText()
{
	return false;
}

/*
=================
idDeclLocal::DefaultDefinition
=================
*/
const char* idDeclLocal::DefaultDefinition() const
{
	return "{ }";
}

/*
=================
idDeclLocal::Parse
=================
*/
bool idDeclLocal::Parse( const char* text, const int textLength, bool allowBinaryVersion )
{
	idLexer src;

	src.LoadMemory( text, textLength, GetFileName(), GetLineNum() );
	src.SetFlags( DECL_LEXER_FLAGS );
	src.SkipUntilString( "{" );
	src.SkipBracedSection( false );
	return true;
}

/*
=================
idDeclLocal::FreeData
=================
*/
void idDeclLocal::FreeData()
{
}

/*
=================
idDeclLocal::List
=================
*/
void idDeclLocal::List() const
{
	common->Printf( "%s\n", GetName() );
}

/*
=================
idDeclLocal::Print
=================
*/
void idDeclLocal::Print() const
{
}

/*
=================
idDeclLocal::Reload
=================
*/
void idDeclLocal::Reload()
{
	this->sourceFile->Reload( false );
}

/*
=================
idDeclLocal::AllocateSelf
=================
*/
void idDeclLocal::AllocateSelf()
{
	if( self == NULL )
	{
		self = declManagerLocal.GetDeclType( ( int )type )->allocator();
		self->base = this;
	}
}

/*
=================
idDeclLocal::ParseLocal
=================
*/
void idDeclLocal::ParseLocal()
{
	const int previousParsingType = declParsingType;
	declParsingType = type;
	declParsedCount++;
	bool generatedDefaultText = false;

	purgedDefault = false;
	AllocateSelf();

	// always free data before parsing
	self->FreeData();

	declManagerLocal.MediaPrint( "parsing %s %s\n", declManagerLocal.declTypes[type]->typeName.c_str(), name.c_str() );

	// if no text source try to generate default text
	if( textSource == NULL )
	{
		generatedDefaultText = self->SetDefaultText();
	}

	// indent for DEFAULTED or media file references
	declManagerLocal.indent++;

	// no text immediately causes a MakeDefault()
	if( textSource == NULL )
	{
		MakeDefault();
		declManagerLocal.indent--;
		declParsingType = previousParsingType;
		return;
	}

	declState = DS_PARSED;

	// parse
	char* declText = ( char* ) _alloca( ( GetTextLength() + 1 ) * sizeof( char ) );
	GetText( declText );
	self->Parse( declText, GetTextLength(), true );

	// free generated text
	if( generatedDefaultText )
	{
		Mem_Free( textSource );
		textSource = NULL;
		textLength = 0;
	}

	declManagerLocal.indent--;
	declParsingType = previousParsingType;
}

/*
=================
idDeclLocal::Purge
=================
*/
void idDeclLocal::Purge()
{
	// never purge things that were referenced outside level load,
	// like the console and menu graphics
	if( parsedOutsideLevelLoad )
	{
		return;
	}

	referencedThisLevel = false;
	MakeDefault();

	// the next Find() for this will re-parse the real data
	declState = DS_UNPARSED;
	purgedDefault = true;
}

/*
=================
idDeclLocal::EverReferenced
=================
*/
bool idDeclLocal::EverReferenced() const
{
	return everReferenced;
}

//puncho start - content check: implicit decls by index
/*
===================
idDeclManagerLocal::GetImplicitDeclBits

The bits grow with the decl list: each decl appended since the last call takes one bit, read from its file, so the
network's test for an implicit decl is one bit, with no AllocateSelf and no virtual call per decl. A decl is appended as
it is created, implicit or about to take its file's text; one implicit when first seen may later be defined by a file,
so a set bit only says "maybe"; a clear bit is final, since no decl is ever moved to the implicit list.
===================
*/
const unsigned int* idDeclManagerLocal::GetImplicitDeclBits( declType_t type, int& numDecls )
{
	const int typeIndex = ( int )type;
	const idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>& decls = linearLists[typeIndex];
	idList<unsigned int, TAG_IDLIB_LIST_DECL>& bits = implicitBits[typeIndex];
	if( implicitBitsDecls[typeIndex] > decls.Num() )
	{
		// the lists were cleared by Shutdown: start over
		implicitBitsDecls[typeIndex] = 0;
		bits.Clear();
	}
	if( implicitBitsDecls[typeIndex] < decls.Num() )
	{
		const int oldWords = bits.Num();
		bits.SetNum( ( decls.Num() + 31 ) >> 5 );
		for( int w = oldWords; w < bits.Num(); w++ )
		{
			bits[w] = 0;
		}
		for( int i = implicitBitsDecls[typeIndex]; i < decls.Num(); i++ )
		{
			if( decls[i]->sourceFile == &implicitDecls )
			{
				bits[i >> 5] |= 1u << ( i & 31 );
			}
		}
		implicitBitsDecls[typeIndex] = decls.Num();
	}
	numDecls = implicitBitsDecls[typeIndex];
	return bits.Ptr();
}

/*
===================
idDeclManagerLocal::GetExplicitDeclRange

Read from each decl's file pointer, so no decl object is allocated (DeclByIndex would AllocateSelf every one)
===================
*/
void idDeclManagerLocal::GetExplicitDeclRange( declType_t type, int& numExplicit, int& explicitBound )
{
	const idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>& decls = linearLists[( int )type];
	numExplicit = 0;
	explicitBound = 0;
	for( int i = 0; i < decls.Num(); i++ )
	{
		if( decls[i]->sourceFile != &implicitDecls )
		{
			numExplicit++;
			explicitBound = i + 1;
		}
	}
}
//puncho end
