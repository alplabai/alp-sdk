{ ==========================================================================
  export_e1m_pinmap.pas  --  Altium DelphiScript

  ONE reusable exporter.  Run it on ANY board project (E1M-EVK,
  E1M-X-EVK, a SoM project, ...) to pull GROUND-TRUTH data out of the
  schematics so Alp SDK board metadata can be DERIVED rather than
  hand-transcribed.  One run writes three CSVs next to each other:

    <base>_pinmap.csv      Net, Designator, PinNumber, PinName
    <base>_components.csv  Designator, Comment, DNP, Parameters, UniqueId
    <base>_variants.csv    Variant, Designator, Kind, UniqueId

  WHY pin NAMES matter: a normal netlist export gives net <-> pin NUMBER
  but drops the pin NAME.  For an E1M / E1M-X module connector (e.g. E2)
  the pin name IS the E1M-X pad (IO4, PWM3, ADC0, ENC0_X, ...), so the
  pin-map yields  pad <-> net <-> on-board chip  in one file.  The
  components dump captures every parameter, so the MPN / Manufacturer
  values come straight from the schematic whatever they are named.

  DNP / ASSEMBLY VARIANTS: a board project can carry several assembly
  VARIANTS (Project -> Variants...).  Each variant overrides the base
  design with a list of component VARIATIONS; a component whose variation
  kind is "Not Fitted" is DNP (Do-Not-Populate) in that variant.  The run
  asks WHICH variant to read (the default is the project's current
  variant, else the first one, or the base "[No Variations]" design when
  the project has none) and stamps a DNP column -- 1 for Not-Fitted, else
  0 -- on every component row, so the derived metadata knows what is
  actually populated on that build.  A variant name that does not match
  aborts the run instead of silently exporting everything as fitted.  A
  third file, <base>_variants.csv, lists every variation of every variant
  (Kind is the numeric TVariationKind) so a missing DNP can be traced.
  Variations are matched to parts by unique id, never by designator; the
  closing message counts Not-Fitted entries that match no part, or several.

  HOW TO RUN
    1. Open the board project so it is the FOCUSED project.
    2. File -> Run Script... -> pick  ExportAll  -> Run.
    3. At the prompt, set the output base path -- RENAME IT PER BOARD
       (e.g. ...\xevk, ...\e1m_evk, ...\v2n).  Default:
         <project folder>\board
    4. At the next prompt, pick the assembly variant to read for DNP.
    5. Send all three CSVs over.

  Builds output in memory and writes with SaveToFile (no lingering file
  handle).  The pin-map is written first, so even if the component pass
  hits a DM_* member name your Altium build spells differently, the
  pin-map CSV is already safely on disk.

  API NOTE: components + nets live on the FLATTENED document, not on
  IProject.  If a DM_* member is "Undeclared identifier", paste it --
  likely per-build swaps: DM_DocumentFlattened<->DM_FlattenedDocument,
  DM_NetName<->DM_FlattenedNetName, DM_PhysicalPartDesignator<->
  DM_PartDesignator, DM_ParameterCount/DM_Parameters/IParameter spelling.
  Variant-side swaps to try the same way: DM_ProjectVariantCount/
  DM_ProjectVariants<->DM_VariantCount/DM_Variants, DM_Description<->
  DM_VariantName, DM_VariationCount/DM_Variations<->DM_GraphicalCount/...,
  DM_PhysicalDesignator<->DM_PhysicalPartDesignator on IComponentVariation,
  and the constant eVariation_NotFitted<->eVariationNotFitted,
  DM_CurrentProjectVariant<->DM_CurrentVariant, DM_UniqueId<->DM_UniqueIdPath.
  ========================================================================== }

{ CSV-quote one field: wrap in double quotes and double any embedded quote.
  Needed because parameter values carry inch marks (0.413" Dia) and some
  pin numbers carry commas (a multi-pad pin "1,10"); left raw, either one
  splits the row into extra columns. }
Function Q(S : String) : String;
Var
    i : Integer;
    r : String;
Begin
    r := '';
    For i := 1 To Length(S) Do
    Begin
        If S[i] = '"' Then r := r + '""' Else r := r + S[i];
    End;
    Result := '"' + r + '"';
End;

{ Quote S only when CSV needs it.  The pin map's Designator and PinNumber
  columns are written bare so that a plain search such as  grep ',U46,'
  finds every pin of a part; only a value like "1,10" is quoted. }
Function QIfNeeded(S : String) : String;
Begin
    Result := S;
    If (Pos(',', S) > 0) Or (Pos('"', S) > 0) Or
       (Pos(#13, S) > 0) Or (Pos(#10, S) > 0) Then Result := Q(S);
End;

{ True when unique-id path Full ends with Tail, on a whole-segment boundary:
  "\SHEET001\PART0001" ends with "\PART0001" and with "PART0001". }
Function IdEndsWith(Full, Tail : String) : Boolean;
Begin
    Result := False;
    If Full = '' Then Exit;
    If Tail = '' Then Exit;
    If Full[1] <> '\' Then Full := '\' + Full;
    If Tail[1] <> '\' Then Tail := '\' + Tail;
    If Length(Tail) > Length(Full) Then Exit;
    Result := Copy(Full, Length(Full) - Length(Tail) + 1, Length(Tail)) = Tail;
End;

{ True when two unique ids name the same part.  A part on a sub-sheet has a
  path, "\<sheet symbol id>\<part id>".  Parts on two instances of one
  repeated sheet share the last segment, so two full paths must agree in
  full; the last segment alone decides only when one side has no path.  A
  blank id matches nothing. }
Function SameUniqueId(A, B : String) : Boolean;
Begin
    Result := IdEndsWith(A, B) Or IdEndsWith(B, A);
End;

{ Return the variant named VarName, or Nil when it is blank or not found. }
Function FindVariant(Prj : IProject; VarName : String) : IProjectVariant;
Var
    v : Integer;
Begin
    Result := Nil;
    If VarName = '' Then Exit;
    For v := 0 To Prj.DM_ProjectVariantCount - 1 Do
        If Prj.DM_ProjectVariants(v).DM_Description = VarName Then
        Begin
            Result := Prj.DM_ProjectVariants(v);
            Exit;
        End;
End;

{ Return the unique ids of the Not-Fitted variations of Vnt.  Altium binds a
  variation to its part by unique id; the designator text stored with it is
  the one it was created with.  After a re-annotation that text can be stale
  (BT?, R?), and after a part is deleted and re-placed under the same
  designator the old variation stays in the project as an orphan whose
  designator now names a different part.  Matching by designator would mark
  that new part DNP, so only the unique id is used.  Empty list for Nil
  (base design, everything fitted).  Caller owns the result. }
Function BuildDnpSet(Vnt : IProjectVariant) : TStringList;
Var
    c         : Integer;
    Variation : IComponentVariation;
Begin
    Result := TStringList.Create;
    If Vnt = Nil Then Exit;
    For c := 0 To Vnt.DM_VariationCount - 1 Do
    Begin
        Variation := Vnt.DM_Variations(c);
        If Variation.DM_VariationKind = eVariation_NotFitted Then
            Result.Add(Variation.DM_UniqueId);
    End;
End;

{ True when Uid names one of the parts in DnpIds. }
Function IsDnp(DnpIds : TStringList; Uid : String) : Boolean;
Var
    n : Integer;
Begin
    Result := False;
    For n := 0 To DnpIds.Count - 1 Do
        If SameUniqueId(DnpIds.Strings[n], Uid) Then Begin Result := True; Exit; End;
End;

{ Number of parts on the flattened document that Uid names.  0 means the
  variation is an orphan; more than 1 means Altium gave no sheet path for a
  part on a repeated sheet, so its instances cannot be told apart. }
Function CountParts(Doc : IDocument; Uid : String) : Integer;
Var
    n : Integer;
Begin
    Result := 0;
    For n := 0 To Doc.DM_ComponentCount - 1 Do
        If SameUniqueId(Doc.DM_Components(n).DM_UniqueId, Uid) Then Result := Result + 1;
End;

{ Ask which variant to read.  Lists the available names in the prompt;
  default is the project's CURRENT variant (the one selected in the
  Projects panel), falling back to the first one. }
Function PickVariant(Prj : IProject) : String;
Var
    v    : Integer;
    names, dflt : String;
    Cur  : IProjectVariant;
Begin
    names := '';
    dflt  := '';
    For v := 0 To Prj.DM_ProjectVariantCount - 1 Do
    Begin
        names := names + '  ' + Prj.DM_ProjectVariants(v).DM_Description + #13#10;
        If v = 0 Then dflt := Prj.DM_ProjectVariants(v).DM_Description;
    End;
    Cur := Prj.DM_CurrentProjectVariant;
    If Cur <> Nil Then dflt := Cur.DM_Description;
    If names = '' Then names := '  (none -- base design, all fitted)' + #13#10;
    Result := InputBox('ALP board export -- assembly variant',
                       'Variant to read for DNP (blank = base, all fitted):' + #13#10 + names,
                       dflt);
End;

Procedure ExportAll;
Var
    WS      : IWorkspace;
    Prj     : IProject;
    Doc     : IDocument;
    i, k    : Integer;
    Pin     : IPin;
    Comp    : IComponent;
    Param   : IParameter;
    base, params, varName, dnp, tmpDir, notes : String;
    nPins, nComps, nDnp, nOrphan, nShared : Integer;
    sl, dnpSet : TStringList;
    Vnt : IProjectVariant;
    Variation : IComponentVariation;
Begin
    WS := GetWorkspace;
    If WS = Nil Then Begin ShowMessage('No workspace open.'); Exit; End;

    Prj := WS.DM_FocusedProject;
    If Prj = Nil Then Begin ShowMessage('Focus a board project first.'); Exit; End;

    Prj.DM_Compile;                       { build connectivity }
    Doc := Prj.DM_DocumentFlattened;      { components + nets live here }
    If Doc = Nil Then Begin ShowMessage('No flattened document.'); Exit; End;

    { Default to the project's own folder -- it always exists and needs no
      %TEMP% expansion (DelphiScript's SaveToFile does NOT expand env vars,
      and this build has no GetEnvironmentVariable).  ExtractFilePath keeps
      the trailing backslash.  (Swap DM_ProjectFullPath<->DM_ProjectFileName
      if "Undeclared".) }
    tmpDir := ExtractFilePath(Prj.DM_ProjectFullPath);
    base := InputBox('ALP board export',
                     'Output base path (no extension) -- rename per board:',
                     tmpDir + 'board');
    If base = '' Then Exit;

    { ---- selected assembly variant -> unique ids of its DNP (Not-Fitted) parts ---- }
    varName := PickVariant(Prj);
    Vnt := FindVariant(Prj, varName);
    If (varName <> '') And (Vnt = Nil) Then
    Begin
        ShowMessage('No variant named "' + varName + '" -- nothing exported.');
        Exit;
    End;
    dnpSet := BuildDnpSet(Vnt);

    { ---- 1) pin map : iterate COMPONENTS -> PINS so EVERY pin is listed, ---- }
    { ---- including UNCONNECTED ones (blank Net), e.g. spare bus pads.    ---- }
    sl := TStringList.Create;
    sl.Add('Net,Designator,PinNumber,PinName');
    For i := 0 To Doc.DM_ComponentCount - 1 Do
    Begin
        Comp := Doc.DM_Components(i);
        For k := 0 To Comp.DM_PinCount - 1 Do
        Begin
            Pin := Comp.DM_Pins(k);
            sl.Add(Q(Pin.DM_FlattenedNetName) + ',' +
                   QIfNeeded(Comp.DM_PhysicalDesignator) + ',' +
                   QIfNeeded(Pin.DM_PinNumber) + ',' + Q(Pin.DM_PinName));
        End;
    End;
    nPins := sl.Count - 1;
    sl.SaveToFile(base + '_pinmap.csv');
    sl.Free;

    { ---- 2) components : designator, comment, ALL parameters (MPN etc.) ---- }
    sl := TStringList.Create;
    sl.Add('Designator,Comment,DNP,Parameters,UniqueId');
    nDnp := 0;
    For i := 0 To Doc.DM_ComponentCount - 1 Do
    Begin
        Comp := Doc.DM_Components(i);
        params := '';
        For k := 0 To Comp.DM_ParameterCount - 1 Do
        Begin
            Param := Comp.DM_Parameters(k);
            params := params + Param.DM_Name + '=' + Param.DM_Value + ' | ';
        End;
        If IsDnp(dnpSet, Comp.DM_UniqueId) Then
        Begin
            dnp := '1';
            Inc(nDnp);
        End
        Else
            dnp := '0';
        sl.Add(Q(Comp.DM_PhysicalDesignator) + ',' + Q(Comp.DM_Comment) + ',' + dnp + ',' +
               Q(params) + ',' + Q(Comp.DM_UniqueId));
    End;
    nComps := sl.Count - 1;
    sl.SaveToFile(base + '_components.csv');
    sl.Free;

    { Not-Fitted entries that did not land on exactly one part. }
    nOrphan := 0;
    nShared := 0;
    For i := 0 To dnpSet.Count - 1 Do
    Begin
        k := CountParts(Doc, dnpSet.Strings[i]);
        If k = 0 Then nOrphan := nOrphan + 1;
        If k > 1 Then nShared := nShared + 1;
    End;
    dnpSet.Free;
    notes := '';
    If nOrphan > 0 Then
        notes := notes + #13#10 + 'NOTE: ' + IntToStr(nOrphan) +
                 ' Not Fitted entries match no part (stale?) -- see the variants CSV.';
    If nShared > 0 Then
        notes := notes + #13#10 + 'WARNING: ' + IntToStr(nShared) +
                 ' Not Fitted entries match several parts, all marked DNP -- check repeated sheets by hand.';

    { ---- 3) variants : every variation of every variant, so a DNP that ---- }
    { ---- did not land in the components file can be traced.           ---- }
    sl := TStringList.Create;
    sl.Add('Variant,Designator,Kind,UniqueId');
    For i := 0 To Prj.DM_ProjectVariantCount - 1 Do
        For k := 0 To Prj.DM_ProjectVariants(i).DM_VariationCount - 1 Do
        Begin
            Variation := Prj.DM_ProjectVariants(i).DM_Variations(k);
            sl.Add(Q(Prj.DM_ProjectVariants(i).DM_Description) + ',' +
                   Q(Variation.DM_PhysicalDesignator) + ',' +
                   IntToStr(Variation.DM_VariationKind) + ',' +
                   Q(Variation.DM_UniqueId));
        End;
    sl.SaveToFile(base + '_variants.csv');
    sl.Free;

    ShowMessage('Done -- ' + IntToStr(nPins) + ' pins, ' + IntToStr(nComps) + ' components, ' +
                IntToStr(nDnp) + ' DNP (variant: ' + varName + '):' + #13#10 +
                base + '_pinmap.csv' + #13#10 + base + '_components.csv' + #13#10 +
                base + '_variants.csv' + notes);
End;
