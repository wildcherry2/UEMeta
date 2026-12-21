from proto.TopLevel_pb2 import FunctionLocations, Hash


class HashableId:
    def __init__(self, decl_id: Hash):
        self.a = decl_id.a
        self.b = decl_id.b
        self.__hash = ((decl_id.a & HashableId.__key_mask) << 64) | (decl_id.b & HashableId.__key_mask)

    def __hash__(self):
        return self.__hash

    def __eq__(self, other: object):
        if not isinstance(other, HashableId):
            return False
        return other.__hash == self.__hash

    def __repr__(self):
        return repr(self.__hash)

    __key_mask = (1 << 64) - 1


class HashableFunctionLocation(HashableId):
    def __init__(self, location: FunctionLocations.FunctionLocation):
        super().__init__(location.decl_id)
        self.location = location
        self._aobs_by_range: dict[tuple[int, int, bool], FunctionLocations.FunctionLocation.AOB] = {}

    def add_aob(self, aob: FunctionLocations.FunctionLocation.AOB, *, is_inlined: bool, is_c2: bool) -> None:
        key = (aob.ip, len(aob.raw), is_inlined)
        stored_aob = self._aobs_by_range.get(key)
        if stored_aob is not None:
            # C1 takes precedence when both constructor names resolve to this range.
            if not is_c2:
                stored_aob.ClearField("is_special_constructor")
            return

        stored_aob = self.location.aobs.add()
        stored_aob.CopyFrom(aob)
        if is_inlined:
            stored_aob.is_inlined = True
        if is_c2:
            stored_aob.is_special_constructor = True
        self._aobs_by_range[key] = stored_aob
