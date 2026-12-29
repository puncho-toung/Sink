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

#ifndef __DECLMANAGER_LOCAL_H__
#define __DECLMANAGER_LOCAL_H__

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
	virtual const char*			GetDeclNameByIndex( declType_t type, int index ) const;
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

extern idDeclManagerLocal declManagerLocal;

void ClearHuffmanFrequencies();
void SetupHuffman();
void ShutdownHuffman();
void ListHuffmanFrequencies_f( const idCmdArgs& args );

int DeclManager_EnterParseLocal( int type );
void DeclManager_LeaveParseLocal( int prevType );

#if !defined( DMAP )
extern const char* const FGD_BOOL_CHOICES;
idStr FGD_CleanString( const char* text );
void FGD_WriteLinkProperties( idFile* file, const bool wroteName, const bool wroteTarget );
#endif

#endif // !__DECLMANAGER_LOCAL_H__
