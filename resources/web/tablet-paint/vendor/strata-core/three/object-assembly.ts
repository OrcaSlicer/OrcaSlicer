import * as THREE from 'three'

export interface ObjectAssembly {
  id: string
  label: string
  memberIds: string[]
  object: THREE.Group
}

export function createObjectAssembly(
  parent: THREE.Object3D,
  id: string,
  label: string,
  members: ReadonlyArray<{ id: string; object: THREE.Object3D }>,
): ObjectAssembly {
  parent.updateWorldMatrix(true, true)
  const bounds = new THREE.Box3()
  members.forEach(({ object }) => bounds.expandByObject(object))
  const centerWorld = bounds.getCenter(new THREE.Vector3())
  const object = new THREE.Group()
  object.name = label
  object.position.copy(parent.worldToLocal(centerWorld))
  object.updateMatrix()
  return { id, label, memberIds: members.map((member) => member.id), object }
}

export function attachObjectAssembly(
  parent: THREE.Object3D,
  assembly: ObjectAssembly,
  members: readonly THREE.Object3D[],
): void {
  if (assembly.object.parent !== parent) parent.add(assembly.object)
  parent.updateWorldMatrix(true, true)
  members.forEach((member) => {
    if (member.parent !== assembly.object) assembly.object.attach(member)
  })
  assembly.object.updateWorldMatrix(true, true)
}

export function detachObjectAssembly(
  parent: THREE.Object3D,
  assembly: ObjectAssembly,
  members: readonly THREE.Object3D[],
): void {
  parent.updateWorldMatrix(true, true)
  members.forEach((member) => {
    if (member.parent === assembly.object) parent.attach(member)
  })
  assembly.object.removeFromParent()
  parent.updateWorldMatrix(true, true)
}
