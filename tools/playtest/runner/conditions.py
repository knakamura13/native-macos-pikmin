"""Conditions of scenario steps: a small, safe subset of Python expressions on telemetry.

    scene == 'gameplay' and captain.x > 100
    ui is None and pikmin.squad >= 20
    near(120, -340, 40) or changed('ui')
    'Good morning' in ui_text

A name that telemetry does not have, or a null, is None. A comparison with None is false, except
`== None`, `is None` and their opposites, so a condition never fails with an error in a state that does
not exist yet.
"""
import ast
import math
import operator

_COMPARE = {
    ast.Eq: operator.eq, ast.NotEq: operator.ne, ast.Lt: operator.lt, ast.LtE: operator.le, ast.Gt: operator.gt,
    ast.GtE: operator.ge, ast.Is: operator.is_, ast.IsNot: operator.is_not,
    ast.In: lambda a, b: b is not None and a in b, ast.NotIn: lambda a, b: b is None or a not in b,
}
_BINARY = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul, ast.Div: operator.truediv, ast.Mod: operator.mod}
_NODES = (ast.Expression, ast.BoolOp, ast.And, ast.Or, ast.UnaryOp, ast.Not, ast.USub, ast.UAdd, ast.Compare, ast.BinOp, ast.Name,
          ast.Load, ast.Attribute, ast.Constant, ast.Call, ast.Tuple, ast.List, ast.Subscript) + tuple(_COMPARE) + tuple(_BINARY)
if hasattr(ast, "Index"):  # Python 3.8
    _NODES += (ast.Index,)


class ConditionError(ValueError):
    pass


class Condition:
    def __init__(self, text, functions=()):
        self.text = text
        try:
            self.tree = ast.parse(text, mode="eval")
        except SyntaxError as error:
            raise ConditionError("condition %r: %s" % (text, error.msg))
        for node in ast.walk(self.tree):
            if not isinstance(node, _NODES):
                raise ConditionError("condition %r: %s is not allowed" % (text, type(node).__name__))
            if isinstance(node, ast.Call):
                if not isinstance(node.func, ast.Name) or node.keywords:
                    raise ConditionError("condition %r: only plain function calls are allowed" % text)
                if functions and node.func.id not in functions and node.func.id not in ("abs", "min", "max", "len", "round", "hypot"):
                    raise ConditionError("condition %r: unknown function %s" % (text, node.func.id))

    def __repr__(self):
        return self.text

    def __call__(self, state, functions=None):
        return self._eval(self.tree.body, state, functions or {})

    def _eval(self, node, state, functions):
        if isinstance(node, ast.Constant):
            return node.value
        if isinstance(node, ast.Name):
            constants = {"true": True, "false": False, "null": None, "none": None}
            return constants[node.id] if node.id in constants else state.get(node.id)
        if isinstance(node, ast.Attribute):
            value = self._eval(node.value, state, functions)
            return value.get(node.attr) if isinstance(value, dict) else None
        if isinstance(node, ast.Subscript):
            value = self._eval(node.value, state, functions)
            index = node.slice.value if type(node.slice).__name__ == "Index" else node.slice
            try:
                return value[self._eval(index, state, functions)]
            except (TypeError, KeyError, IndexError):
                return None
        if isinstance(node, (ast.Tuple, ast.List)):
            return [self._eval(item, state, functions) for item in node.elts]
        if isinstance(node, ast.BoolOp):
            result = None
            for item in node.values:
                result = self._eval(item, state, functions)
                if bool(result) != isinstance(node.op, ast.And):
                    return result
            return result
        if isinstance(node, ast.UnaryOp):
            value = self._eval(node.operand, state, functions)
            if isinstance(node.op, ast.Not):
                return not value
            if value is None:
                return None
            return -value if isinstance(node.op, ast.USub) else value
        if isinstance(node, ast.BinOp):
            left, right = self._eval(node.left, state, functions), self._eval(node.right, state, functions)
            if left is None or right is None:
                return None
            return _BINARY[type(node.op)](left, right)
        if isinstance(node, ast.Compare):
            left = self._eval(node.left, state, functions)
            for op, item in zip(node.ops, node.comparators):
                right = self._eval(item, state, functions)
                if (left is None or right is None) and isinstance(op, (ast.Lt, ast.LtE, ast.Gt, ast.GtE)):
                    return False
                try:
                    if not _COMPARE[type(op)](left, right):
                        return False
                except TypeError:
                    return False
                left = right
            return True
        if isinstance(node, ast.Call):
            arguments = [self._eval(item, state, functions) for item in node.args]
            builtin = {"abs": abs, "min": min, "max": max, "len": len, "round": round, "hypot": math.hypot}
            function = functions.get(node.func.id) or builtin.get(node.func.id)
            if function is None:
                raise ConditionError("condition %r: unknown function %s" % (self.text, node.func.id))
            if node.func.id in builtin and any(a is None for a in arguments):
                return None
            return function(*arguments)
        raise ConditionError("condition %r: %s is not allowed" % (self.text, type(node).__name__))
